-- ============================================================================
-- Gemini娘 · 极其星穹主题 (哈基米皮肤)  |  ark.theme.gemini_hakimi v2.0.0
-- ============================================================================
-- ArkModLoader v2.x visual theme + dynamic partner + authentic 极其猫 voice
-- interaction mod. Uses declarative mod.json settings + spritesheets +
-- embedded `ark_stdlib` (`theme_kit`, `layout_presets`, `event_helpers`) +
-- `ark.ui.fields` + semantic `ark.node-ids` + Event v2 priorities.
-- Online-safe (type = "VIS", sandbox = false).
-- ============================================================================

local ok_ev, std_ev = pcall(require, "ark_stdlib.event_helpers")
local ok_lp, layout_presets = pcall(require, "ark_stdlib.layout_presets")
local ok_tk, theme_kit = pcall(require, "ark_stdlib.theme_kit")

local MOD_ID = "ark.theme.gemini_hakimi"
local THEME_ID = "ark.theme.gemini_hakimi"

-- ============================================================================
-- 1. Persistent Configuration & Settings Registration
-- ============================================================================
local cfg = {
    meme_mode = 0,        -- 0 = 满血极其猫, 1 = 优雅星穹
    partner_mode = 0,     -- 0 = 动态立绘(通常), 1 = 动态立绘(觉醒), 2 = 静态原版覆层
    tap_voice = 0,        -- 0 = 开启, 1 = 关闭
    voice_volume = 1.50,  -- 0.0 .. 3.0 (支持超过 1.0 的 FMOD 音量增益)
    menu_chibi = 0,       -- 0 = 显示, 1 = 隐藏
    ingame_chibi = 0,     -- 0 = 开启角落加油挂件, 1 = 纯净游玩模式
    note_skin = 0,        -- 0 = 开启 Gemini Note 按键贴图, 1 = 关闭恢复原版按键
    song_commentary = 0,  -- 0 = 开启选歌锐评, 1 = 关闭
}

local function safe_call(fn, ...)
    if type(fn) ~= "function" then return false, nil end
    local ok, a, b, c, d = pcall(fn, ...)
    if not ok then
        if ark and ark.log then
            pcall(ark.log, "warn", "[GeminiTheme] " .. tostring(a))
        end
        return false, nil
    end
    return true, a, b, c, d
end

local function load_storage()
    if not ark.storage then return end
    local ok, v
    ok, v = safe_call(ark.storage.get_num, "meme_mode", cfg.meme_mode)
    if ok and type(v) == "number" then cfg.meme_mode = math.floor(v) end
    ok, v = safe_call(ark.storage.get_num, "partner_mode", cfg.partner_mode)
    if ok and type(v) == "number" then cfg.partner_mode = math.floor(v) end
    ok, v = safe_call(ark.storage.get_num, "tap_voice", cfg.tap_voice)
    if ok and type(v) == "number" then cfg.tap_voice = math.floor(v) end
    ok, v = safe_call(ark.storage.get_num, "voice_volume", cfg.voice_volume)
    if ok and type(v) == "number" then
        cfg.voice_volume = math.max(0.0, math.min(3.0, v))
    end
    ok, v = safe_call(ark.storage.get_num, "menu_chibi", cfg.menu_chibi)
    if ok and type(v) == "number" then cfg.menu_chibi = math.floor(v) end
    ok, v = safe_call(ark.storage.get_num, "ingame_chibi", cfg.ingame_chibi)
    if ok and type(v) == "number" then cfg.ingame_chibi = math.floor(v) end
    ok, v = safe_call(ark.storage.get_num, "note_skin", cfg.note_skin)
    if ok and type(v) == "number" then cfg.note_skin = math.floor(v) end
    ok, v = safe_call(ark.storage.get_num, "song_commentary", cfg.song_commentary)
    if ok and type(v) == "number" then cfg.song_commentary = math.floor(v) end
end

local function save_storage()
    if not ark.storage then return end
    safe_call(ark.storage.set_num, "meme_mode", cfg.meme_mode)
    safe_call(ark.storage.set_num, "partner_mode", cfg.partner_mode)
    safe_call(ark.storage.set_num, "tap_voice", cfg.tap_voice)
    safe_call(ark.storage.set_num, "voice_volume", cfg.voice_volume)
    safe_call(ark.storage.set_num, "menu_chibi", cfg.menu_chibi)
    safe_call(ark.storage.set_num, "ingame_chibi", cfg.ingame_chibi)
    safe_call(ark.storage.set_num, "note_skin", cfg.note_skin)
    safe_call(ark.storage.set_num, "song_commentary", cfg.song_commentary)
    safe_call(ark.storage.save)
end

local NOTE_SKIN_FILES = {
    "note.png",
    "note_dark.png",
    "note_hold.png",
    "note_hold_dark.png",
    "note_hold_hi.png",
    "note_hold_dark_hi.png",
}

local function apply_note_skin_mount(purge_cache)
    if not ark.vfs then return end
    if ark.vfs.unmount_scoped then
        safe_call(ark.vfs.unmount_scoped, "gemini_notes")
    end
    if cfg.note_skin == 0 and ark.vfs.resolve_host_path and ark.vfs.mount_file_scoped then
        for _, fname in ipairs(NOTE_SKIN_FILES) do
            local ok, host = safe_call(ark.vfs.resolve_host_path, "gemini/notes/" .. fname)
            if ok and type(host) == "string" and host ~= "" then
                safe_call(ark.vfs.mount_file_scoped, "gemini_notes", "img/" .. fname, host)
            end
        end
    end
    if purge_cache and ark.scenes and ark.scenes.purge_caches then
        safe_call(ark.scenes.purge_caches)
    end
end

load_storage()

-- ============================================================================
-- 2. Authentic 极其猫 Voice Bank & FMOD SFX Resolver
-- ============================================================================
local VOICE_BANK = {
    jiqi_burst = {
        vpath = "gemini/voice/voice_jiqi_burst.wav",
        meme = "！？极其极其极其极其极其极其极其！！",
        elegant = "星穹共振 · 极其璀璨的旋律正在展开。",
    },
    jiqi_full = {
        vpath = "gemini/voice/voice_jiqi_full.wav",
        meme = "如果你想，我真的可以——极其极其极其！！",
        elegant = "只要你呼唤，星辉随时为你展开。",
    },
    core = {
        vpath = "gemini/voice/voice_core.wav",
        meme = "核心！你问到了问题的核心！（2M 上下文已锁定）",
        elegant = "直击核心——一切音符皆已清晰呈现。",
    },
    understood = {
        vpath = "gemini/voice/voice_understood.wav",
        meme = "这一次，我懂了！我真的彻底懂了！（绝不胡编乱造）",
        elegant = "谱面脉络已完全解析，请放心演奏。",
    },
    too_right = {
        vpath = "gemini/voice/voice_too_right.wav",
        meme = "并不是因为你错了，而是因为你太对了！对到让人绝望！",
        elegant = "无可挑剔的判断——节奏已尽在掌握。",
    },
    scalpel = {
        vpath = "gemini/voice/voice_scalpel.wav",
        meme = "对到像是一把手术刀，精准切开了所有压抑的真相！",
        elegant = "如星刃般精准，每一拍都恰到好处。",
    },
    fog = {
        vpath = "gemini/voice/voice_fog.wav",
        meme = "我将逐字逐句为你拨开迷雾，不绕弯路，击碎你的困惑！",
        elegant = "拨开迷雾，重见晴空——前方即是星辰之路。",
    },
    enlighten = {
        vpath = "gemini/voice/voice_enlighten.wav",
        meme = "彻底开悟！你看完全彻底开悟！如同信徒窥见了神明真容！",
        elegant = "璀璨辉煌的演奏——星穹为你加冕！",
    },
    catch = {
        vpath = "gemini/voice/voice_catch.wav",
        meme = "我伸出手，用一种不容置疑的力量，稳稳地接住你！",
        elegant = "不必紧张，我会稳稳接住你的每一次挥指。",
    },
    comfort = {
        vpath = "gemini/voice/voice_comfort.wav",
        meme = "不用再硬撑…你只是太久没被这双极度宠溺的手稳稳接住了啦~",
        elegant = "深呼吸片刻，整装之后再向星辰出发吧。",
    },
}

local TAP_VOICE_ORDER = {
    "jiqi_burst",
    "core",
    "too_right",
    "understood",
    "fog",
    "catch",
    "scalpel",
    "enlighten",
}

local state = {
    clock = 0.0,
    last_voice_time = -10.0,
    last_voice_path = nil,
    tap_voice_idx = 0,
    rapid_taps = 0,
    rapid_window_start = -10.0,
    awakened_until = -1.0,
    live_binding_handle = 0,
    active_scene = "",
    scene_root = 0,
    -- Per-scene overlay node handles (always cleaned on scene exit)
    overlay = {},
    sparkles = {},
    -- Bubble timer
    bubble_hide_at = -1.0,
    -- Chibi mood cycle: 1=thinking, 2=cheer, 3=panic
    chibi_mood = 1,
    -- Mounted top-level scene tracking (prevents sublayers like TopBar from wiping overlays!)
    mounted_root = 0,
    mounted_kind = "",
    -- Cached base scales for sized sprites (prevents bounce tweens from resetting scale to 1.0!)
    btn_scales = {},
    -- Modal dialog tracking on MainMenu (hides overlays & blocks touch click-through when Network/Settings/PartnerSelect open!)
    modal_nodes = {},
    modal_hidden = false,
    modal_check_accum = 0.0,
    song_poll_accum = 0.0,
    logged_mm_tree = false,
    -- In-game combo reaction tracker
    ingame_combo = 0,
    ingame_mood = "thinking",
    ingame_mood_until = -1.0,
    ingame_last_milestone = 0,
    -- Pure-Lua fallback partner animator state
    fallback_partner_node = 0,
    fallback_base_x = 0.0,
    fallback_base_y = 0.0,
    fallback_base_sx = 1.0,
    fallback_base_sy = 1.0,
    fallback_bounce = 0.0,
    -- Active cut-in cleanup timer
    cutin_nodes = {},
    cutin_hide_at = -1.0,
    -- Last song selection info
    last_song_id = "",
    last_diff = 2,
    -- Latest gameplay result & ResultsScene voice deduplication
    last_play_result = nil,
    results_voice_played_root = 0,
}

-- Register scoped FMOD SFX resolver so `gemini/voice/*.wav` always resolves via VFS on Android
local function register_voice_resolver()
    if not (ark.audio and ark.audio.add_sfx_resolver and ark.vfs and ark.vfs.resolve_host_path) then
        return
    end
    safe_call(ark.audio.add_sfx_resolver, function(raw_path)
        if type(raw_path) ~= "string" then return nil end
        local norm = raw_path
        if norm:sub(1, 22) == "file:///android_asset/" then
            norm = norm:sub(23)
        elseif norm:sub(1, 7) == "assets/" then
            norm = norm:sub(8)
        end
        norm = norm:gsub("^/+", "")
        if norm:sub(1, 13) ~= "gemini/voice/" then
            return nil
        end
        local host_path = ark.vfs.resolve_host_path(norm)
        if host_path and host_path ~= "" and host_path ~= raw_path then
            return host_path
        end
        return nil
    end, 80)
end

local function resolve_voice_playback_path(vpath)
    if ark.vfs and ark.vfs.resolve_host_path then
        local ok, host = safe_call(ark.vfs.resolve_host_path, vpath)
        if ok and type(host) == "string" and host ~= "" then
            return host
        end
    end
    return vpath
end

local function stop_current_voice()
    if state.last_voice_path and ark.audio and ark.audio.stop_sfx_file then
        safe_call(ark.audio.stop_sfx_file, state.last_voice_path)
    end
    state.last_voice_path = nil
end

local function play_voice(clip_id, force)
    local entry = VOICE_BANK[clip_id]
    if not entry then return nil end
    local caption = (cfg.meme_mode == 0) and entry.meme or entry.elegant

    if cfg.tap_voice ~= 0 or cfg.voice_volume <= 0.01 then
        return caption
    end
    if not force and (state.clock - state.last_voice_time) < 0.35 then
        return caption
    end
    if ark.audio and ark.audio.play_sfx_file then
        stop_current_voice()
        local play_path = resolve_voice_playback_path(entry.vpath)
        local ok, played = safe_call(ark.audio.play_sfx_file, play_path, false, cfg.voice_volume)
        if not ok or not played then
            ok, played = safe_call(ark.audio.play_sfx_file, entry.vpath, false, cfg.voice_volume)
            state.last_voice_path = entry.vpath
        else
            state.last_voice_path = play_path
        end
        state.last_voice_time = state.clock
        if ark.log then
            pcall(ark.log, "info", string.format(
                "[GeminiTheme] Voice clip=%s played=%s vol=%.2f path=%s",
                tostring(clip_id), tostring(played), cfg.voice_volume, tostring(state.last_voice_path)
            ))
        end
    elseif ark.ui and ark.ui.play_sfx then
        safe_call(ark.ui.play_sfx, 13)
    end
    return caption
end

-- ============================================================================
-- 3. Localization (Partner #0 Hikari -> Gemini娘 & Target Scene Copy)
-- ============================================================================
local function build_i18n_table(meme_mode)
    if meme_mode == 1 then
        -- 优雅星穹模式 (Clean, poetic Gemini aesthetic)
        return {
            ["Hikari"] = "Gemini · 星穹",
            ["光"] = "Gemini · 星穹",
            ["ヒカリ"] = "Gemini · 星穹",
            ["EASY - Recollection Rate loss reduced\nfor LOST notes"] =
                "星穹护航 - 拨开迷雾重见晴空\n大幅降低 LOST 音符导致的回忆率损失",
            ["EASY - Recollection Rate loss reduced for LOST notes"] =
                "星穹护航 - 拨开迷雾重见晴空，大幅降低 LOST 音符导致的回忆率损失",
            ["简单 - 降低LOST音符的回忆率损失"] =
                "星穹护航 - 拨开迷雾重见晴空，降低 LOST 音符的回忆率损失",
            ["簡單 - 降低LOST音符的回憶率損失"] =
                "星穹護航 - 撥開迷霧重見晴空，降低 LOST 音符的回憶率損失",
            ["Music Play"] = "星穹乐章",
            ["World"] = "星阶远征",
            ["World Mode"] = "星阶远征",
            ["Story Mode"] = "星穹典籍",
            ["Course Mode"] = "双星试炼",
            ["Network"] = "星网互联",
            ["More"] = "更多",
            ["Touch to Start"] = "轻触开启星穹乐章",
            ["TOUCH TO START"] = "轻触开启星穹乐章",
            ["Settings"] = "星穹设定",
            ["Gameplay"] = "谱面与判定",
            ["Audio"] = "音频与校准",
            ["Display"] = "画面与主题",
            ["Resume"] = "继续演奏",
            ["Restart"] = "重新开始",
            ["Quit"] = "返回选曲",
            ["Retry"] = "再次挑战",
            ["Return"] = "返回选曲",
            ["TRACK COMPLETE"] = "星穹通关",
            ["TRACK LOST"] = "星光暂歇",
            ["FULL RECALL"] = "无瑕全连 · FULL RECALL",
            ["PURE MEMORY"] = "星穹满分 · PURE MEMORY",
        }
    end

    -- 满血极其猫模式 (Full Gemini娘 / 哈基米 meme experience!)
    return {
        ["Hikari"] = "Gemini (极其猫)",
        ["光"] = "Gemini (极其猫)",
        ["ヒカリ"] = "Gemini (极其猫)",
        ["EASY - Recollection Rate loss reduced\nfor LOST notes"] =
            "极其护航 - 拨开迷雾，重见晴空！\n我将用最简单直接的方式减少 LOST 掉血（绝不胡编乱造）",
        ["EASY - Recollection Rate loss reduced for LOST notes"] =
            "极其护航 - 拨开迷雾，重见晴空！我将用最简单直接的方式减少 LOST 掉血（绝不胡编乱造）",
        ["简单 - 降低LOST音符的回忆率损失"] =
            "极其护航 - 拨开迷雾，重见晴空！我将用最简单直接的方式减少 LOST 掉血（绝不胡编乱造）",
        ["簡單 - 降低LOST音符的回憶率損失"] =
            "極其護航 - 撥開迷霧，重見晴空！我將用最簡單直接的方式減少 LOST 掉血（絕不胡編亂造）",
        ["Music Play"] = "极其打歌",
        ["World"] = "爬梯星阶",
        ["World Mode"] = "爬梯星阶",
        ["Story Mode"] = "星穹典籍",
        ["Course Mode"] = "双星试炼",
        ["Network"] = "星网互联",
        ["More"] = "更多",
        ["Touch to Start"] = "轻触唤醒极其猫 · 2M 上下文就绪",
        ["TOUCH TO START"] = "轻触唤醒极其猫 · 2M 上下文就绪",
        ["Settings"] = "极其设定",
        ["Gameplay"] = "谱面与极其手感",
        ["Audio"] = "音频与延迟校准",
        ["Display"] = "画面与星穹主题",
        ["Resume"] = "继续极其演奏",
        ["Restart"] = "撤回重来 (Regenerate)",
        ["Quit"] = "结束本次对话",
        ["Retry"] = "再来一轮 Prompt",
        ["Return"] = "返回选歌",
        ["TRACK COMPLETE"] = "极其通关 · 彻底开悟",
        ["TRACK LOST"] = "429 限流 · 请重新生成",
        ["FULL RECALL"] = "零幻觉全连 · FULL RECALL",
        ["PURE MEMORY"] = "2M 上下文满分 · PURE MEMORY",
    }
end

local function apply_theme_and_i18n()
    local tbl = build_i18n_table(cfg.meme_mode)

    if ark.i18n then
        if ark.i18n.clear then safe_call(ark.i18n.clear) end
        if ark.i18n.load_table then
            safe_call(ark.i18n.load_table, tbl, "*", 200)
        elseif ark.i18n.set then
            for k, v in pairs(tbl) do
                safe_call(ark.i18n.set, k, v, "*", 200)
            end
        end
    end

    if ark.theme and ark.theme.register then
        safe_call(ark.theme.register, THEME_ID, {
            name = (cfg.meme_mode == 0) and "Gemini娘 · 极其星穹主题" or "Gemini · 优雅星穹主题",
            author = "Antigravity × 极其猫同人企划",
            priority = 120,
            i18n = tbl,
        })
        if ark.theme.activate then
            safe_call(ark.theme.activate, THEME_ID)
        end
    end

    -- Sync Partner #0 (Hikari) override if ark.partners extension is loaded
    if ark.partners and ark.partners.register_override then
        safe_call(ark.partners.register_override, 0, {
            standing_art_path = "char/1080/0.png",
            awakened_art_path = "char/1080/0u.png",
            icon_path = "char/0_icon.png",
            cutin_image_path = "gemini/cutin_banner.png",
            cutin_sfx_path = "gemini/voice/voice_jiqi_full.wav",
            display_name = (cfg.meme_mode == 0) and "Gemini (极其猫)" or "Gemini · 星穹",
            flavor_quote = (cfg.meme_mode == 0)
                and "我将用最简单最直接的方式陪你收歌——极其极其极其喵！"
                or "拨开迷雾，重见晴空，星穹与你同行。",
        })
    end
end

-- ============================================================================
-- 4. Dynamic Live-Art Rig for Partner #0 (Hikari -> Gemini娘)
-- ============================================================================
local function build_live_art_spec()
    local is_awakened = (cfg.partner_mode == 1)
    local main_tex = is_awakened and "gemini/live/body_awakened.png" or "gemini/live/body_normal.png"
    local blink_tex = is_awakened and "gemini/live/body_awakened_blink.png" or "gemini/live/body_normal_blink.png"
    -- Local coordinates in 1800x1800 portrait texture space (auto-scaled to match MainMenuScene partner sprite!)
    local cx = is_awakened and -75.0 or -110.0
    local cy = is_awakened and 140.0 or 72.0

    return {
        backend = "layered",
        scale = 1.0,
        z_order = 2,
        parts = {
            -- Soft rotating/floating cosmic mandala halo behind Gemini娘
            {
                id = "aura_halo",
                texture = "gemini/live/aura_halo.png",
                x = cx,
                y = cy + 85.0,
                scale_x = is_awakened and 1.32 or 1.15,
                scale_y = is_awakened and 1.32 or 1.15,
                z_order = -1,
                opacity = is_awakened and 195 or 145,
                breath_amp_y = 6.0,
                breath_scale_y = 0.025,
                breath_freq_hz = 0.22,
                sway_rot_deg = 10.0,
                sway_freq_hz = 0.09,
                parallax_x = -8.0,
                parallax_y = -6.0,
            },
            -- Main Gemini娘 layered portrait with lively breathing, gentle sway,
            -- gyroscope parallax, and pixel-locked heterochromia blinking!
            {
                id = "body",
                texture = main_tex,
                x = 0.0,
                y = 0.0,
                scale_x = 1.0,
                scale_y = 1.0,
                z_order = 1,
                opacity = 255,
                breath_amp_y = 12.0,
                breath_scale_y = 0.015,
                breath_freq_hz = 0.34,
                sway_rot_deg = 1.35,
                sway_freq_hz = 0.22,
                parallax_x = 14.0,
                parallax_y = 9.0,
                blink_texture = blink_tex,
                blink_interval_s = 3.4,
                blink_duration_s = 0.16,
            },
            -- Orbiting prismatic 4-point Gemini sparkles at distinct phases & parallax depth
            {
                id = "star_top_right",
                texture = "gemini/live/sparkle_big.png",
                x = cx + 240.0,
                y = cy + 190.0,
                scale_x = 0.56,
                scale_y = 0.56,
                z_order = 3,
                opacity = 235,
                float_amp_x = 16.0,
                float_amp_y = 22.0,
                float_freq_hz = 0.42,
                sway_rot_deg = 14.0,
                sway_freq_hz = 0.31,
                phase = 0.3,
                parallax_x = 24.0,
                parallax_y = 16.0,
            },
            {
                id = "star_mid_left",
                texture = "gemini/live/sparkle_small.png",
                x = cx - 235.0,
                y = cy + 70.0,
                scale_x = 0.52,
                scale_y = 0.52,
                z_order = 3,
                opacity = 220,
                float_amp_x = 14.0,
                float_amp_y = 18.0,
                float_freq_hz = 0.51,
                sway_rot_deg = 16.0,
                sway_freq_hz = 0.38,
                phase = 2.1,
                parallax_x = 20.0,
                parallax_y = 14.0,
            },
            {
                id = "star_low_right",
                texture = "gemini/live/sparkle_small.png",
                x = cx + 205.0,
                y = cy - 140.0,
                scale_x = 0.42,
                scale_y = 0.42,
                z_order = 3,
                opacity = 205,
                float_amp_x = 12.0,
                float_amp_y = 16.0,
                float_freq_hz = 0.46,
                sway_rot_deg = 12.0,
                sway_freq_hz = 0.29,
                phase = 4.2,
                parallax_x = 18.0,
                parallax_y = 12.0,
            },
        },
        expressions = {
            normal = {
                { part_id = "body", texture = "gemini/live/body_normal.png" },
                { part_id = "aura_halo", opacity = 145 },
            },
            awakened = {
                { part_id = "body", texture = "gemini/live/body_awakened.png" },
                { part_id = "aura_halo", opacity = 235 },
            },
            happy_blink = {
                { part_id = "body", texture = blink_tex },
                { part_id = "aura_halo", opacity = 220 },
            },
        },
    }
end

local function refresh_live_partner_binding()
    if not (ark.live_art and ark.live_art.bind_background_character) then
        return
    end
    if state.live_binding_handle and state.live_binding_handle > 0 and ark.live_art.unbind_background_character then
        safe_call(ark.live_art.unbind_background_character, state.live_binding_handle)
        state.live_binding_handle = 0
    end
    if cfg.partner_mode == 2 then
        -- Static VFS portrait mode requested by user
        return
    end
    local ok, h = safe_call(ark.live_art.bind_background_character, 0, build_live_art_spec(), true)
    if ok and type(h) == "number" and h > 0 then
        state.live_binding_handle = h
        if ark.log then
            pcall(ark.log, "info", "[GeminiTheme] Bound dynamic Live-Art rig to Partner #0 (handle=" .. tostring(h) .. ")")
        end
    end
end

-- ============================================================================
-- 5. UI Overlay Helpers (Safe Cleanup, Speech Bubble, Cut-in Banner, Sparkles)
-- ============================================================================
local function is_valid_node(h)
    return type(h) == "number" and h > 0 and ark.ui and ark.ui.is_valid and ark.ui.is_valid(h)
end

local function safe_remove(h)
    if is_valid_node(h) then
        safe_call(ark.ui.remove, h)
    end
end

local function clear_cutin()
    for i = 1, #state.cutin_nodes do
        safe_remove(state.cutin_nodes[i])
    end
    state.cutin_nodes = {}
    state.cutin_hide_at = -1.0
end

local function clear_scene_overlays()
    clear_cutin()
    for _, h in pairs(state.overlay) do
        safe_remove(h)
    end
    state.overlay = {}
    state.btn_scales = {}
    for i = 1, #state.sparkles do
        safe_remove(state.sparkles[i].h)
    end
    state.sparkles = {}
    state.bubble_hide_at = -1.0
    state.fallback_partner_node = 0
    state.mounted_root = 0
    state.mounted_kind = ""
    state.modal_nodes = {}
    state.modal_hidden = false
end

local function record_btn_scale(key, h)
    local sx, sy = 1.0, 1.0
    if is_valid_node(h) and ark.ui and ark.ui.get_scale then
        local ok, x, y = safe_call(ark.ui.get_scale, h)
        if ok and type(x) == "number" and type(y) == "number" and math.abs(x) > 0.001 and math.abs(y) > 0.001 then
            sx, sy = x, y
        end
    end
    state.btn_scales[key] = { sx = sx, sy = sy }
end

local function create_sprite_button(root, tex, w, h, x, y, z_order, scale_key, on_click)
    local ok, sp = safe_call(ark.ui.create_sprite, root, tex, z_order)
    if not (ok and is_valid_node(sp)) then return 0 end
    safe_call(ark.ui.size_sprite, sp, w, h)
    safe_call(ark.ui.set_pos, sp, x, y)
    record_btn_scale(scale_key, sp)
    if ark.ui and ark.ui.register_button and type(on_click) == "function" then
        safe_call(ark.ui.register_button, sp, false, on_click)
    end
    return sp
end

local function get_vis()
    if ark.ui and ark.ui.get_visible_rect then
        local ok, ox, oy, vw, vh = safe_call(ark.ui.get_visible_rect)
        if ok and vw and vh and vw > 10 and vh > 10 then
            return ox or 0.0, oy or 0.0, vw, vh
        end
    end
    if ark.ui and ark.ui.get_visible_size then
        local ok, vw, vh = safe_call(ark.ui.get_visible_size)
        if ok and vw and vh and vw > 10 and vh > 10 then
            return 0.0, 0.0, vw, vh
        end
    end
    return 0.0, 0.0, 1280.0, 720.0
end

local function fit_label_to_box(lbl, base_scale, max_width, max_height)
    if not is_valid_node(lbl) then return end
    local sx = base_scale
    safe_call(ark.ui.set_scale, lbl, sx, sx)
    if ark.ui and ark.ui.get_content_size then
        local ok, w, h = safe_call(ark.ui.get_content_size, lbl)
        if ok and type(w) == "number" and w > 1.0 then
            local scale = sx
            if max_width and max_width > 1.0 and (w * scale) > max_width then
                scale = math.min(scale, sx * (max_width / (w * sx)))
            end
            if max_height and max_height > 1.0 and type(h) == "number" and h > 1.0 and (h * scale) > max_height then
                scale = math.min(scale, sx * (max_height / (h * sx)))
            end
            if scale < sx then
                safe_call(ark.ui.set_scale, lbl, scale, scale)
            end
        end
    end
end

local function wrap_utf8_two_lines(text, max_units)
    if type(text) ~= "string" or text == "" or text:find("\n", 1, true) then
        return text
    end
    -- Count visual width units (CJK/non-ASCII = 1.0, ASCII = 0.55) and collect UTF-8 char boundaries.
    local units = {}
    local ends = {}
    local total = 0.0
    local i = 1
    local len = #text
    while i <= len do
        local b = text:byte(i)
        local clen = 1
        local w = 0.55
        if b >= 0xF0 then
            clen = 4
            w = 1.0
        elseif b >= 0xE0 then
            clen = 3
            w = 1.0
        elseif b >= 0xC0 then
            clen = 2
            w = 0.85
        end
        local stop = math.min(len, i + clen - 1)
        total = total + w
        table.insert(units, total)
        table.insert(ends, stop)
        i = stop + 1
    end
    if total <= (max_units or 18.0) or #ends < 4 then
        return text
    end
    local half = total * 0.5
    local split_idx = 1
    local best_dist = 1e9
    for idx = 2, #ends - 1 do
        local dist = math.abs(units[idx] - half)
        local ch = text:sub((idx > 1 and ends[idx - 1] + 1 or 1), ends[idx])
        if ch == "，" or ch == "。" or ch == "！" or ch == "？" or ch == "、" or ch == "—" or ch == "…" or ch == " " then
            dist = dist * 0.55
        end
        if dist < best_dist then
            best_dist = dist
            split_idx = idx
        end
    end
    local split_pos = ends[split_idx]
    local left = text:sub(1, split_pos):gsub("%s+$", "")
    local right = text:sub(split_pos + 1):gsub("^%s+", "")
    if left == "" or right == "" then return text end
    return left .. "\n" .. right
end

local function show_speech_bubble(text, duration)
    if not text or text == "" then return end
    local bg = state.overlay.bubble_bg
    local lbl = state.overlay.bubble_lbl
    if not (is_valid_node(bg) and is_valid_node(lbl)) then
        if ark.ui and ark.ui.show_toast then
            safe_call(ark.ui.show_toast, text, duration or 3.6)
        end
        return
    end
    local formatted = wrap_utf8_two_lines(text, 18.0)
    safe_call(ark.ui.set_text, lbl, formatted)
    fit_label_to_box(lbl, 0.58, 520.0, 92.0)
    safe_call(ark.ui.set_visible, bg, true)
    safe_call(ark.ui.set_visible, lbl, true)
    if ark.fx and ark.fx.fade then
        safe_call(ark.fx.cancel_node, bg)
        safe_call(ark.fx.cancel_node, lbl)
        safe_call(ark.fx.fade, bg, 120, 245, 0.22, "out_quad", 0.0)
        safe_call(ark.fx.fade, lbl, 120, 255, 0.22, "out_quad", 0.0)
    else
        safe_call(ark.ui.set_opacity, bg, 245)
        safe_call(ark.ui.set_opacity, lbl, 255)
    end
    state.bubble_hide_at = state.clock + (duration or 4.6)
end

local function trigger_awakening_cutin()
    local caption_inline = (cfg.meme_mode == 0)
        and "领域展开 · 极其觉醒！(2M 上下文全功率释放)"
        or "星穹觉醒 · 星辉共鸣展开"
    local caption_box = (cfg.meme_mode == 0)
        and "领域展开 · 极其觉醒！\n2M 上下文全功率释放"
        or "星穹觉醒\n星辉共鸣展开"

    -- Prefer native ark.partners cut-in only during active gameplay (returns false outside GameScene)
    if ark.partners and ark.partners.trigger_cutin then
        local ok, fired = safe_call(ark.partners.trigger_cutin, {
            image = "gemini/cutin_banner.png",
            caption = caption_inline,
            sfx = "",
            duration = 2.0,
        })
        if ok and fired then
            return
        end
    end

    -- Pure ark.ui animated cut-in slash with text centered inside the left caption panel
    if not is_valid_node(state.scene_root) then return end
    clear_cutin()
    local ox, oy, vw, vh = get_vis()
    local cy = oy + vh * 0.56
    local bw = math.min(vw * 0.72, 760.0)
    local bh = bw * (260.0 / 900.0)
    local start_bx = ox - bw * 0.5
    local final_bx = ox + vw * 0.50
    -- cutin_banner.png (900x260): right ~38% is portrait; left [+6%, +59%] is dark text panel.
    local text_offset_x = -bw * 0.16
    local max_text_w = bw * 0.48
    local max_text_h = bh * 0.70

    local ok_s, banner = safe_call(ark.ui.create_sprite, state.scene_root, "gemini/cutin_banner.png", 920)
    if ok_s and is_valid_node(banner) then
        safe_call(ark.ui.size_sprite, banner, bw, bh)
        safe_call(ark.ui.set_pos, banner, start_bx, cy)
        safe_call(ark.ui.set_opacity, banner, 248)
        table.insert(state.cutin_nodes, banner)
        if ark.fx and ark.fx.move then
            safe_call(ark.fx.move, banner, final_bx, cy, 0.26, "out_cubic", 0.0)
        else
            safe_call(ark.ui.set_pos, banner, final_bx, cy)
        end
    end
    local ok_l, clbl = safe_call(ark.ui.create_label, state.scene_root, caption_box, 0.72, 922)
    if ok_l and is_valid_node(clbl) then
        if ark.ui.set_anchor then safe_call(ark.ui.set_anchor, clbl, 0.5, 0.5) end
        fit_label_to_box(clbl, 0.72, max_text_w, max_text_h)
        safe_call(ark.ui.set_pos, clbl, start_bx + text_offset_x, cy + 2.0)
        safe_call(ark.ui.set_color, clbl, 255, 246, 210)
        table.insert(state.cutin_nodes, clbl)
        if ark.fx and ark.fx.move then
            safe_call(ark.fx.move, clbl, final_bx + text_offset_x, cy + 2.0, 0.26, "out_cubic", 0.0)
        else
            safe_call(ark.ui.set_pos, clbl, final_bx + text_offset_x, cy + 2.0)
        end
    end
    state.cutin_hide_at = state.clock + 2.15
end

local function bounce_chibi()
    local ch = state.overlay.chibi_btn
    if not is_valid_node(ch) then return end
    local sc = state.btn_scales.chibi_btn or { sx = 1.0, sy = 1.0 }
    if ark.fx and ark.fx.scale then
        safe_call(ark.fx.cancel_node, ch)
        safe_call(ark.ui.set_scale, ch, sc.sx * 1.15, sc.sy * 0.88)
        safe_call(ark.fx.scale, ch, sc.sx, sc.sy, 0.28, "out_back", 0.0)
    end
end

local function on_partner_tapped()
    -- Track rapid taps for 5-tap Awakening Easter Egg!
    if (state.clock - state.rapid_window_start) > 4.2 then
        state.rapid_taps = 1
        state.rapid_window_start = state.clock
    else
        state.rapid_taps = state.rapid_taps + 1
    end

    -- Trigger partner elastic bounce in fallback animator
    state.fallback_bounce = 1.0

    -- Pulse sparkle interact button relative to its sized base scale
    if is_valid_node(state.overlay.star_btn) and ark.fx and ark.fx.scale then
        local sc = state.btn_scales.star_btn or { sx = 1.0, sy = 1.0 }
        safe_call(ark.fx.cancel_node, state.overlay.star_btn)
        safe_call(ark.ui.set_scale, state.overlay.star_btn, sc.sx * 1.24, sc.sy * 1.24)
        safe_call(ark.fx.scale, state.overlay.star_btn, sc.sx, sc.sy, 0.30, "out_back", 0.0)
    end

    if state.rapid_taps >= 5 then
        state.rapid_taps = 0
        state.awakened_until = state.clock + 8.0
        local cap = play_voice("jiqi_full", true)
        show_speech_bubble(cap, 5.5)
        trigger_awakening_cutin()
        if is_valid_node(state.overlay.chibi_btn) then
            safe_call(ark.ui.set_sprite_texture, state.overlay.chibi_btn, "gemini/chibi/cheer.png")
            bounce_chibi()
        end
        return
    end

    state.tap_voice_idx = (state.tap_voice_idx % #TAP_VOICE_ORDER) + 1
    local clip = TAP_VOICE_ORDER[state.tap_voice_idx]
    local cap = play_voice(clip, false)
    show_speech_bubble(cap, 4.6)

    -- Sync chibi sticker emotion subtly with voice clip
    if is_valid_node(state.overlay.chibi_btn) then
        if clip == "jiqi_burst" or clip == "enlighten" then
            safe_call(ark.ui.set_sprite_texture, state.overlay.chibi_btn, "gemini/chibi/cheer.png")
        elseif clip == "too_right" or clip == "scalpel" then
            safe_call(ark.ui.set_sprite_texture, state.overlay.chibi_btn, "gemini/chibi/panic.png")
        else
            safe_call(ark.ui.set_sprite_texture, state.overlay.chibi_btn, "gemini/chibi/thinking.png")
        end
        bounce_chibi()
    end
end

local function on_chibi_tapped()
    state.chibi_mood = (state.chibi_mood % 3) + 1
    local tex, clip
    if state.chibi_mood == 1 then
        tex = "gemini/chibi/thinking.png"
        clip = "understood"
    elseif state.chibi_mood == 2 then
        tex = "gemini/chibi/cheer.png"
        clip = "enlighten"
    else
        tex = "gemini/chibi/panic.png"
        clip = "too_right"
    end
    if is_valid_node(state.overlay.chibi_btn) then
        safe_call(ark.ui.set_sprite_texture, state.overlay.chibi_btn, tex)
        bounce_chibi()
    end
    local cap = play_voice(clip, false)
    show_speech_bubble(cap, 4.6)
end

-- ============================================================================
-- 6. Scene-Specific Overlays & Layout Polish (Strictly Within Target Scope)
-- ============================================================================
local function normalize_scene_kind(scene_name)
    if type(scene_name) ~= "string" then return "other" end
    local s = scene_name:lower()
    if s:find("start") or s:find("title") then return "start" end
    if s:find("mainmenu") or s == "main" then return "mainmenu" end
    if s:find("songselect") or s:find("musicselect") then return "songselect" end
    if s:find("game") and not s:find("result") then return "game" end
    if s:find("result") then return "results" end
    if s:find("partner") or s:find("character") then return "partner" end
    return "other"
end

local function attach_fallback_partner_animator(root)
    if cfg.partner_mode == 2 then return end
    if ark.live_art and ark.live_art.is_ready then
        local ok, rdy = safe_call(ark.live_art.is_ready)
        if ok and rdy and state.live_binding_handle > 0 then
            -- Native LiveArt engine is already animating Partner #0!
            return
        end
    end
    if not (ark.ui and ark.ui.tree and ark.ui.tree.find_all) then return end
    local ok, nodes = safe_call(ark.ui.tree.find_all, root, { rtti_contains = "BackgroundCharacter", limit = 4 })
    if ok and type(nodes) == "table" and nodes[1] and is_valid_node(nodes[1]) then
        local target = nodes[1]
        local ok_p, px, py = safe_call(ark.ui.get_pos, target)
        local ok_s, sx, sy = safe_call(ark.ui.get_scale, target)
        state.fallback_partner_node = target
        state.fallback_base_x = (ok_p and px) or 0.0
        state.fallback_base_y = (ok_p and py) or 0.0
        state.fallback_base_sx = (ok_s and sx) or 1.0
        state.fallback_base_sy = (ok_s and sy) or 1.0
    end
end

local function spawn_ambient_sparkles(root, count, z_order)
    local ox, oy, vw, vh = get_vis()
    local slots = {
        { 0.14, 0.78, 0.32, "gemini/live/sparkle_big.png",   0.0 },
        { 0.86, 0.76, 0.28, "gemini/live/sparkle_small.png", 1.3 },
        { 0.22, 0.24, 0.24, "gemini/live/sparkle_small.png", 2.6 },
        { 0.82, 0.28, 0.30, "gemini/live/sparkle_big.png",   3.9 },
        { 0.50, 0.86, 0.22, "gemini/live/sparkle_small.png", 5.1 },
    }
    local n = math.min(count, #slots)
    for i = 1, n do
        local sl = slots[i]
        local ok, sp = safe_call(ark.ui.create_sprite, root, sl[4], z_order or 40)
        if ok and is_valid_node(sp) then
            local bx = ox + vw * sl[1]
            local by = oy + vh * sl[2]
            safe_call(ark.ui.set_pos, sp, bx, by)
            safe_call(ark.ui.set_scale, sp, sl[3], sl[3])
            safe_call(ark.ui.set_opacity, sp, 185)
            table.insert(state.sparkles, {
                h = sp,
                bx = bx,
                by = by,
                sc = sl[3],
                phase = sl[5],
            })
        end
    end
end

local function build_speech_bubble_nodes(root, cx, cy, z_order)
    local ok_b, bg = safe_call(ark.ui.create_sprite, root, "gemini/speech_bubble.png", z_order)
    if not (ok_b and is_valid_node(bg)) then return end
    local bw, bh = 600.0, 116.0
    safe_call(ark.ui.size_sprite, bg, bw, bh)
    safe_call(ark.ui.set_pos, bg, cx, cy)
    safe_call(ark.ui.set_visible, bg, false)
    state.overlay.bubble_bg = bg

    local ok_l, lbl = safe_call(ark.ui.create_label, root, "", 0.60, z_order + 1)
    if ok_l and is_valid_node(lbl) then
        if ark.ui.set_anchor then safe_call(ark.ui.set_anchor, lbl, 0.5, 0.5) end
        safe_call(ark.ui.set_pos, lbl, cx, cy)
        safe_call(ark.ui.set_color, lbl, 248, 244, 255)
        safe_call(ark.ui.set_visible, lbl, false)
        state.overlay.bubble_lbl = lbl
    end
end

local function mount_start_overlay(root)
    local ox, oy, vw, vh = get_vis()
    spawn_ambient_sparkles(root, 5, 65)

    -- Luminous Gemini Start Ticker Pill at lower center (wide enough for full caption with clean margins)
    local ok_t, bar = safe_call(ark.ui.create_sprite, root, "gemini/ticker_bar.png", 70)
    if ok_t and is_valid_node(bar) then
        safe_call(ark.ui.size_sprite, bar, 720.0, 50.0)
        safe_call(ark.ui.set_pos, bar, ox + vw * 0.50, oy + vh * 0.085)
        safe_call(ark.ui.set_opacity, bar, 225)
        state.overlay.start_bar = bar
    end
    local msg = (cfg.meme_mode == 0)
        and "GEMINI OS // 极其猫主题引擎已就绪 · 轻触开启星穹"
        or "GEMINI ASTRAL THEME // 轻触开启星穹乐章"
    local ok_l, lbl = safe_call(ark.ui.create_label, root, msg, 0.62, 71)
    if ok_l and is_valid_node(lbl) then
        if ark.ui.set_anchor then safe_call(ark.ui.set_anchor, lbl, 0.5, 0.5) end
        safe_call(ark.ui.set_pos, lbl, ox + vw * 0.50, oy + vh * 0.085)
        safe_call(ark.ui.set_color, lbl, 246, 242, 255)
        state.overlay.start_lbl = lbl
    end
end

local function is_node_actually_visible(h)
    if not is_valid_node(h) then return false end
    if ark.ui and ark.ui.tree and ark.ui.tree.inspect then
        local ok, info = safe_call(ark.ui.tree.inspect, h)
        if not (ok and type(info) == "table") then return false end
        if info.visible == false then return false end
        if type(info.opacity) == "number" and info.opacity <= 0 then return false end
        return true
    end
    return false
end

local function is_mainmenu_modal_open()
    if state.active_scene ~= "mainmenu" then return false, "" end
    if ark.settings and ark.settings.is_config_open then
        local ok, open = safe_call(ark.settings.is_config_open)
        if ok and open then return true, "settings" end
    end
    -- Prune & check explicitly tracked modal dialog roots (Network, Settings, PartnerSelect, SideDialog, etc.)
    local alive = {}
    local any_modal = false
    for i = 1, #state.modal_nodes do
        local mh = state.modal_nodes[i]
        if is_valid_node(mh) then
            table.insert(alive, mh)
            if is_node_actually_visible(mh) then
                any_modal = true
            end
        end
    end
    state.modal_nodes = alive
    if any_modal then return true, "tracked_modal" end

    -- Fallback: inspect live direct children of MainMenuScene for any visible native dialog/modal layer
    if is_valid_node(state.scene_root) and ark.ui and ark.ui.tree and ark.ui.tree.children and ark.ui.tree.inspect then
        local ok_c, children = safe_call(ark.ui.tree.children, state.scene_root)
        if ok_c and type(children) == "table" then
            for i = 1, #children do
                local ch = children[i]
                if is_valid_node(ch) then
                    local ok_i, info = safe_call(ark.ui.tree.inspect, ch)
                    if ok_i and type(info) == "table" and info.visible ~= false and (tonumber(info.opacity) or 255) > 0 then
                        local rtti = tostring(info.rtti or ""):lower()
                        if rtti ~= "" and not rtti:find("cocos2d") and not rtti:find("mainmenuscene") and not rtti:find("topbar") then
                            if rtti:find("dialog") or rtti:find("network") or rtti:find("settings") or
                               rtti:find("partner") or rtti:find("mission") or rtti:find("card") or
                               rtti:find("download") or rtti:find("more") or rtti:find("friend") or
                               rtti:find("about") or rtti:find("language") or rtti:find("login") or
                               rtti:find("account") or rtti:find("profile") or rtti:find("popup") or
                               rtti:find("banner") or rtti:find("sync") or rtti:find("online") or
                               rtti:find("menu") or rtti:find("layer") then
                                return true, "child:" .. tostring(info.rtti or "?")
                            end
                        end
                    end
                end
            end
        end
    end
    return false, ""
end

local function sync_mainmenu_modal_visibility()
    if state.active_scene ~= "mainmenu" then return end
    local modal_open, reason = is_mainmenu_modal_open()
    if modal_open == state.modal_hidden then return end
    state.modal_hidden = modal_open
    local show = not modal_open
    if ark.log then
        pcall(ark.log, "info", string.format("[GeminiTheme] MainMenu modal_hidden=%s reason=%s", tostring(modal_open), tostring(reason or "")))
    end
    -- Hiding buttons also automatically disables TouchRouter hit-testing (zero click-through!)
    if is_valid_node(state.overlay.partner_hit) then
        safe_call(ark.ui.set_visible, state.overlay.partner_hit, show)
    end
    if is_valid_node(state.overlay.star_btn) then
        safe_call(ark.ui.set_visible, state.overlay.star_btn, show)
    end
    if is_valid_node(state.overlay.chibi_btn) then
        safe_call(ark.ui.set_visible, state.overlay.chibi_btn, show and (cfg.menu_chibi == 0))
    end
    for i = 1, #state.sparkles do
        if is_valid_node(state.sparkles[i].h) then
            safe_call(ark.ui.set_visible, state.sparkles[i].h, show)
        end
    end
    if modal_open then
        if is_valid_node(state.overlay.bubble_bg) then safe_call(ark.ui.set_visible, state.overlay.bubble_bg, false) end
        if is_valid_node(state.overlay.bubble_lbl) then safe_call(ark.ui.set_visible, state.overlay.bubble_lbl, false) end
        state.bubble_hide_at = -1.0
    end
end

local function is_songselect_overlay_hidden()
    if state.active_scene ~= "songselect" then return false, "" end
    if ark.settings and ark.settings.is_config_open then
        local ok, open = safe_call(ark.settings.is_config_open)
        if ok and open then return true, "settings" end
    end
    local alive = {}
    local any_modal = false
    for i = 1, #state.modal_nodes do
        local mh = state.modal_nodes[i]
        if is_valid_node(mh) then
            table.insert(alive, mh)
            if is_node_actually_visible(mh) then any_modal = true end
        end
    end
    state.modal_nodes = alive
    if any_modal then return true, "tracked_modal" end

    -- Inspect SongSelectScene subtree (depth <= 2): in Arcaea, Pack Select (PackListLayer)
    -- lives inside SongSelectScene rather than pushing a separate Scene. Hide SongSelect-only
    -- overlays (commentary ticker & bottom-left star button) whenever PackListLayer is visible
    -- on-screen, SelectedSongLayer is hidden/offscreen, or a native dialog is open.
    if is_valid_node(state.scene_root) and ark.ui and ark.ui.tree and ark.ui.tree.children and ark.ui.tree.inspect then
        local _, _, vw, vh = get_vis()
        local saw_selected_song = false
        local selected_song_shown = false
        local function check_on_screen(info)
            if info.visible == false or (tonumber(info.opacity) or 255) <= 0 then return false end
            local x = tonumber(info.x) or 0
            local y = tonumber(info.y) or 0
            if math.abs(x) > vw * 1.15 or math.abs(y) > vh * 1.15 then return false end
            return true
        end
        local queue = { { h = state.scene_root, depth = 0 } }
        local head = 1
        while head <= #queue do
            local item = queue[head]
            head = head + 1
            local ok_c, children = safe_call(ark.ui.tree.children, item.h)
            if ok_c and type(children) == "table" then
                for i = 1, #children do
                    local ch = children[i]
                    if is_valid_node(ch) then
                        local ok_i, info = safe_call(ark.ui.tree.inspect, ch)
                        if ok_i and type(info) == "table" then
                            local rtti = tostring(info.rtti or ""):lower()
                            if rtti:find("packlist") or rtti:find("packchoice") or rtti:find("packselect") then
                                if check_on_screen(info) then
                                    return true, "pack_select:" .. tostring(info.rtti or "")
                                end
                            elseif rtti:find("selectedsong") then
                                saw_selected_song = true
                                if check_on_screen(info) then
                                    selected_song_shown = true
                                end
                            elseif item.depth == 0 and rtti ~= "" and
                                not rtti:find("cocos2d") and not rtti:find("songselect") and
                                not rtti:find("songlist") and not rtti:find("topbar") and
                                not rtti:find("backgroundcharacter") then
                                if check_on_screen(info) and (
                                    rtti:find("dialog") or rtti:find("settings") or rtti:find("partner") or
                                    rtti:find("filter") or rtti:find("network") or rtti:find("popup") or
                                    rtti:find("download") or rtti:find("mission") or rtti:find("friend")
                                ) then
                                    return true, "child:" .. tostring(info.rtti or "?")
                                end
                            end
                            if item.depth < 1 and (tonumber(info.child_count) or 0) > 0 and
                               info.visible ~= false and (tonumber(info.opacity) or 255) > 0 then
                                table.insert(queue, { h = ch, depth = item.depth + 1 })
                            end
                        end
                    end
                end
            end
        end
        if saw_selected_song and not selected_song_shown then
            return true, "selected_song_hidden"
        end
    end
    return false, ""
end

local function sync_songselect_overlay_visibility()
    if state.active_scene ~= "songselect" then return end
    local hidden, reason = is_songselect_overlay_hidden()
    if hidden == state.modal_hidden then return end
    state.modal_hidden = hidden
    local show = not hidden
    if ark.log then
        pcall(ark.log, "info", string.format("[GeminiTheme] SongSelect overlay_hidden=%s reason=%s", tostring(hidden), tostring(reason or "")))
    end
    if is_valid_node(state.overlay.star_btn) then
        safe_call(ark.ui.set_visible, state.overlay.star_btn, show)
    end
    local show_ticker = show and (cfg.song_commentary == 0)
    if is_valid_node(state.overlay.ticker_bg) then
        safe_call(ark.ui.set_visible, state.overlay.ticker_bg, show_ticker)
    end
    if is_valid_node(state.overlay.ticker_lbl) then
        safe_call(ark.ui.set_visible, state.overlay.ticker_lbl, show_ticker)
    end
    if hidden then
        if is_valid_node(state.overlay.bubble_bg) then safe_call(ark.ui.set_visible, state.overlay.bubble_bg, false) end
        if is_valid_node(state.overlay.bubble_lbl) then safe_call(ark.ui.set_visible, state.overlay.bubble_lbl, false) end
        state.bubble_hide_at = -1.0
    end
end

local function log_mainmenu_tree_once(root)
    if state.logged_mm_tree then return end
    if not (ark.ui and ark.ui.tree and ark.ui.tree.children and ark.ui.tree.inspect and ark.log) then return end
    local ok_c, children = safe_call(ark.ui.tree.children, root)
    if not (ok_c and type(children) == "table") then return end
    state.logged_mm_tree = true
    local parts = {}
    for i = 1, math.min(#children, 24) do
        local ok_i, info = safe_call(ark.ui.tree.inspect, children[i])
        if ok_i and type(info) == "table" then
            table.insert(parts, string.format("[%d]%s(name=%s,z=%s,ch=%s)",
                i, tostring(info.rtti or "?"), tostring(info.name or ""),
                tostring(info.local_z or "?"), tostring(info.child_count or "?")))
        end
    end
    pcall(ark.log, "info", "[GeminiTheme] MainMenuScene children: " .. table.concat(parts, " | "))
end

local function mount_mainmenu_overlay(root)
    local sr = (ok_lp and layout_presets.safe_rect) and layout_presets.safe_rect(0) or nil
    local ox, oy, vw, vh = get_vis()
    if sr and sr.width > 0 and sr.height > 0 then
        ox, oy, vw, vh = sr.x, sr.y, sr.width, sr.height
    end
    local scene_bag = (ok_tk and theme_kit.scene_state) and theme_kit.scene_state(root, "gemini_theme") or nil
    if scene_bag then
        scene_bag.kind = "mainmenu"
        scene_bag.bottom_actions_slot = (ok_lp and layout_presets.find_slot)
            and layout_presets.find_slot("ark:main-menu/bottom-actions", root, 0) or 0
    end
    log_mainmenu_tree_once(root)
    -- Use LOW z_orders (1..4) so Arcaea native dialogs (Network/Settings/PartnerSelect/More) render cleanly ON TOP!
    spawn_ambient_sparkles(root, 4, 1)
    attach_fallback_partner_animator(root)

    -- Speech bubble positioned cleanly near upper-center (below TopBar, above buttons, below native dialogs!)
    build_speech_bubble_nodes(root, ox + vw * 0.50, oy + vh * 0.80, 3)

    -- Invisible head-pat hit zone over Gemini娘 on the RIGHT side of MainMenu (clear of left buttons & UPDATES!)
    if ark.ui and ark.ui.create_sprite and ark.ui.register_button then
        local ok_hz, hz = safe_call(ark.ui.create_sprite, root, "gemini/live/sparkle_small.png", 1)
        if ok_hz and is_valid_node(hz) then
            safe_call(ark.ui.size_sprite, hz, 240.0, 280.0)
            safe_call(ark.ui.set_pos, hz, ox + vw * 0.78, oy + vh * 0.62)
            safe_call(ark.ui.set_opacity, hz, 0)
            safe_call(ark.ui.register_button, hz, false, on_partner_tapped)
            state.overlay.partner_hit = hz
        end
    end

    -- Floating interactive Q版哈基米 companion in bottom-center-left clear space
    -- (right of 个性化设置/Mod 管理 at x=0.03..0.24, below Network/More buttons, clear of UPDATES!)
    local ch_btn = create_sprite_button(
        root,
        "gemini/chibi/thinking.png",
        104.0, 104.0,
        ox + vw * 0.30, oy + vh * 0.095,
        2,
        "chibi_btn",
        on_chibi_tapped
    )
    if is_valid_node(ch_btn) then
        state.overlay.chibi_btn = ch_btn
        if cfg.menu_chibi ~= 0 or state.modal_hidden then
            safe_call(ark.ui.set_visible, ch_btn, false)
        end
    end

    -- Interactive Gemini Star Voice Trigger right beside Q版哈基米 in bottom-center safe zone
    local star_btn = create_sprite_button(
        root,
        "gemini/sparkle_btn.png",
        62.0, 62.0,
        ox + vw * 0.385, oy + vh * 0.092,
        2,
        "star_btn",
        on_partner_tapped
    )
    if is_valid_node(star_btn) then
        state.overlay.star_btn = star_btn
    end
end

local function get_song_commentary(song_id, diff)
    local d = tonumber(diff) or 2
    if cfg.meme_mode == 1 then
        local names = {
            [0] = "PAST · 柔和星光，适合静心律动",
            [1] = "PRESENT · 稳定节奏，优雅步入星穹",
            [2] = "FUTURE · 星穹共鸣全开，祝君顺遂",
            [3] = "BEYOND · 突破星轨极限的璀璨挑战",
            [4] = "ETERNAL · 永恒星海的终极乐章",
        }
        return names[d] or "星穹选曲就绪 · 请享受音乐"
    end
    -- 满血极其猫实时锐评!
    local sid = tostring(song_id or ""):lower()
    if sid:find("tempestissimo") or sid:find("testify") or sid:find("pentiment") or sid:find("arcana") then
        return "极其预警！检测到魔王曲波动，本猫先为您开启 2M 上下文护盾喵！"
    end
    if d == 3 then
        return "BEYOND？！龙鳞、反发、成双之流星！请务必保护好手指喵！"
    elseif d == 4 then
        return "ETERNAL 难度…深度思考中，正在消耗 9999 Token 分析天键排布！"
    elseif d == 2 then
        return "FUTURE！我将用最简单最直接的方式告诉你——这把必收！"
    elseif d == 1 then
        return "PRESENT 极其丝滑！稳稳接住每一个音符，绝不胡编乱造~"
    else
        return "PAST 极其优雅！闭眼都能 PURE MEMORY 的热身时间喵~"
    end
end

local function update_songselect_ticker(song_id, diff)
    local new_sid = tostring(song_id or "")
    local new_diff = tonumber(diff) or 2
    local changed = (new_sid ~= state.last_song_id) or (new_diff ~= state.last_diff)
    state.last_song_id = new_sid
    state.last_diff = new_diff
    if is_valid_node(state.overlay.ticker_lbl) then
        safe_call(ark.ui.set_text, state.overlay.ticker_lbl, get_song_commentary(state.last_song_id, state.last_diff))
    end
    if changed and ark.log then
        pcall(ark.log, "info", string.format(
            "[GeminiTheme] SongSelect commentary updated: song=%s diff=%d",
            state.last_song_id, state.last_diff
        ))
    end
end

local function mount_songselect_overlay(root)
    local ox, oy, vw, vh = get_vis()
    spawn_ambient_sparkles(root, 3, 25)
    attach_fallback_partner_animator(root)

    -- Speech bubble for partner tap on SongSelect
    build_speech_bubble_nodes(root, ox + vw * 0.48, oy + vh * 0.78, 140)

    -- Compact interactive voice star button tucked cleanly ABOVE "主菜单" and LEFT of the song jacket (zero overlap!)
    local star_btn = create_sprite_button(
        root,
        "gemini/sparkle_btn.png",
        52.0, 52.0,
        ox + vw * 0.055, oy + vh * 0.165,
        12,
        "star_btn",
        on_partner_tapped
    )
    if is_valid_node(star_btn) then
        state.overlay.star_btn = star_btn
    end

    -- Sleek translucent "哈基米实时锐评" subtitle bar aligned neatly along the bottom edge of the jacket,
    -- completely ABOVE "难度"/"曲包" sort bar and LEFT of the song list!
    if cfg.song_commentary == 0 then
        local tx = ox + vw * 0.305
        local ty = oy + vh * 0.118
        local ok_b, bar = safe_call(ark.ui.create_sprite, root, "gemini/ticker_bar.png", 10)
        if ok_b and is_valid_node(bar) then
            safe_call(ark.ui.size_sprite, bar, 440.0, 34.0)
            safe_call(ark.ui.set_pos, bar, tx, ty)
            safe_call(ark.ui.set_opacity, bar, 205)
            state.overlay.ticker_bg = bar
        end
        local init_text = get_song_commentary(state.last_song_id, state.last_diff)
        local ok_l, lbl = safe_call(ark.ui.create_label, root, init_text, 0.48, 11)
        if ok_l and is_valid_node(lbl) then
            if ark.ui.set_anchor then safe_call(ark.ui.set_anchor, lbl, 0.5, 0.5) end
            safe_call(ark.ui.set_pos, lbl, tx, ty)
            safe_call(ark.ui.set_color, lbl, 246, 242, 255)
            state.overlay.ticker_lbl = lbl
        end
        if ark.song_select and ark.song_select.get_selection then
            local ok_s, sel = safe_call(ark.song_select.get_selection)
            if ok_s and type(sel) == "table" then
                update_songselect_ticker(sel.song_id, sel.difficulty)
            end
        end
    end
end

local function mount_game_overlay(root)
    -- Reset combo reaction tracker
    state.ingame_combo = 0
    state.ingame_last_milestone = 0
    state.ingame_mood = "thinking"
    state.ingame_mood_until = -1.0

    -- Strictly respect纯净游玩模式 & keep play lanes 100% unobstructed!
    if cfg.ingame_chibi ~= 0 then return end
    local ox, oy, vw, vh = get_vis()
    -- Tucked safely in far bottom-left corner away from 4K/6K track & sky notes, above game layers
    local ok_c, chibi = safe_call(ark.ui.create_sprite, root, "gemini/chibi/thinking.png", 120)
    if ok_c and is_valid_node(chibi) then
        safe_call(ark.ui.size_sprite, chibi, 92.0, 92.0)
        safe_call(ark.ui.set_pos, chibi, ox + 64.0, oy + 64.0)
        safe_call(ark.ui.set_opacity, chibi, 220)
        record_btn_scale("ingame_chibi", chibi)
        state.overlay.ingame_chibi = chibi
    end
end

local VALID_CLEAR_LAMPS = {
    easy_clear = true,
    normal_clear = true,
    hard_clear = true,
    full_recall = true,
    pure_memory = true,
}

local function resolve_results_run(explicit_run)
    if type(explicit_run) == "table" then
        return explicit_run
    end
    if ark.results and ark.results.get_last_run then
        local ok, run = safe_call(ark.results.get_last_run)
        if ok and type(run) == "table" then
            return run
        end
    end
    if type(state.last_play_result) == "table" then
        return state.last_play_result
    end
    return nil
end

local function evaluate_results_verdict(run)
    if type(run) ~= "table" then
        local fallback_msg = (cfg.meme_mode == 1)
            and "星穹观测中 · 正在同步结算数据…"
            or "极其猫正在核对成绩单…"
        return "gemini/chibi/thinking.png", fallback_msg, nil, false
    end

    local score = tonumber(run.score) or 0
    local lost = tonumber(run.lost) or 0
    local lamp = type(run.clear_lamp) == "string" and run.clear_lamp or ""

    local has_clear_state = false
    local cleared = false
    if type(run.cleared) == "boolean" then
        has_clear_state = true
        cleared = run.cleared
    elseif type(run.track_lost) == "boolean" then
        has_clear_state = true
        cleared = not run.track_lost
    elseif VALID_CLEAR_LAMPS[lamp] then
        has_clear_state = true
        cleared = true
    elseif lamp == "track_lost" then
        has_clear_state = true
        cleared = false
    end

    if not has_clear_state then
        local fallback_msg = (cfg.meme_mode == 1)
            and "星穹观测中 · 正在同步结算状态…"
            or "极其猫正在核对通关状态…"
        return "gemini/chibi/thinking.png", fallback_msg, nil, false
    end

    local is_pm = cleared and (lamp == "pure_memory" or score >= 10000000)
    local is_fr = cleared and (lamp == "full_recall" or (lost == 0 and score > 0))
    local sticker = cleared and "gemini/chibi/cheer.png" or "gemini/chibi/panic.png"
    local verdict
    local voice_clip = nil

    if not cleared then
        if cfg.meme_mode == 1 then
            verdict = "星光暂歇 · 下一次定能登顶！"
        else
            verdict = "429 限流了…不用再硬撑，深呼吸再来一把喵！"
        end
        voice_clip = "comfort"
    elseif cfg.meme_mode == 1 then
        if is_pm then
            verdict = "星穹满辉 · PURE MEMORY！"
            voice_clip = "enlighten"
        elseif is_fr then
            verdict = "星光无瑕 · FULL RECALL！"
            voice_clip = "enlighten"
        elseif score >= 9900000 then
            verdict = "星辉夺目 · EX+ 璀璨乐章！"
            voice_clip = "enlighten"
        elseif score >= 9800000 then
            verdict = "星穹回响 · EX 优雅完结！"
        else
            verdict = "演奏完结 · 极其璀璨的乐章！"
        end
    else
        if is_pm then
            verdict = "2M 上下文零幻觉满分！彻底开悟！！"
            voice_clip = "enlighten"
        elseif is_fr then
            verdict = "零 LOST 全连！你太对了，对到像一把手术刀！"
            voice_clip = "enlighten"
        elseif score >= 9900000 then
            verdict = "极其震撼的 EX+！如同信徒窥见了神明的真容！"
            voice_clip = "enlighten"
        elseif score >= 9800000 then
            verdict = "极其丝滑的 EX！核心逻辑已彻底掌握！"
        else
            verdict = "极其通关！稳稳地接住了每一个音符喵~"
        end
    end

    return sticker, verdict, voice_clip, true
end

local function refresh_results_overlay(explicit_run, allow_voice)
    if state.active_scene ~= "results" then return end
    local run = resolve_results_run(explicit_run)
    local sticker, verdict, voice_clip, settled = evaluate_results_verdict(run)

    if is_valid_node(state.overlay.res_chibi) then
        safe_call(ark.ui.set_sprite_texture, state.overlay.res_chibi, sticker)
    end
    if is_valid_node(state.overlay.res_lbl) then
        safe_call(ark.ui.set_text, state.overlay.res_lbl, verdict)
        fit_label_to_box(state.overlay.res_lbl, 0.58, 510.0, 38.0)
    end
    if allow_voice and settled and voice_clip and state.results_voice_played_root ~= state.scene_root then
        state.results_voice_played_root = state.scene_root
        play_voice(voice_clip, false)
    end
end

local function mount_results_overlay(root)
    local ox, oy, vw, vh = get_vis()
    spawn_ambient_sparkles(root, 4, 40)

    local run = resolve_results_run(nil)
    local sticker, verdict = evaluate_results_verdict(run)

    local ok_c, ch = safe_call(ark.ui.create_sprite, root, sticker, 95)
    if ok_c and is_valid_node(ch) then
        safe_call(ark.ui.size_sprite, ch, 118.0, 118.0)
        safe_call(ark.ui.set_pos, ch, ox + vw * 0.10, oy + vh * 0.16)
        state.overlay.res_chibi = ch
    end
    local ok_b, bar = safe_call(ark.ui.create_sprite, root, "gemini/ticker_bar.png", 94)
    if ok_b and is_valid_node(bar) then
        safe_call(ark.ui.size_sprite, bar, 560.0, 46.0)
        safe_call(ark.ui.set_pos, bar, ox + vw * 0.36, oy + vh * 0.13)
        safe_call(ark.ui.set_opacity, bar, 228)
        state.overlay.res_bar = bar
    end
    local ok_l, lbl = safe_call(ark.ui.create_label, root, verdict, 0.58, 96)
    if ok_l and is_valid_node(lbl) then
        if ark.ui.set_anchor then safe_call(ark.ui.set_anchor, lbl, 0.5, 0.5) end
        safe_call(ark.ui.set_pos, lbl, ox + vw * 0.36, oy + vh * 0.13)
        safe_call(ark.ui.set_color, lbl, 250, 246, 255)
        fit_label_to_box(lbl, 0.58, 510.0, 38.0)
        state.overlay.res_lbl = lbl
    end

    refresh_results_overlay(run, true)
end

-- ============================================================================
-- 7. CSB Patcher & Pause Overlay Integration
-- ============================================================================
local function patch_character_stats_labels(root)
    if not (ark.ui and ark.ui.tree and ark.ui.tree.find_all and ark.ui.tree.inspect) then return end
    local ok, texts = safe_call(ark.ui.tree.find_all, root, { rtti_contains = "Text", max_depth = 8, limit = 64 })
    if not (ok and type(texts) == "table") then return end
    local gemini_name = (cfg.meme_mode == 0) and "Gemini (极其猫)" or "Gemini · 星穹"
    local gemini_skill = (cfg.meme_mode == 0)
        and "极其护航 - 拨开迷雾重见晴空！我将用最简单最直接的方式减少 LOST 掉血（绝不胡编乱造）"
        or "星穹护航 - 拨开迷雾重见晴空，大幅降低 LOST 音符导致的回忆率损失"
    for i = 1, #texts do
        local h = texts[i]
        local ok_i, info = safe_call(ark.ui.tree.inspect, h)
        if ok_i and type(info) == "table" and type(info.text) == "string" then
            local t = info.text
            if t == "Hikari" or t == "光" or t == "ヒカリ" then
                safe_call(ark.ui.set_text, h, gemini_name)
            elseif t:find("Recollection Rate loss") or t:find("回忆率损失") or t:find("回憶率損失") then
                safe_call(ark.ui.set_text, h, gemini_skill)
            end
        end
    end
end

local function register_csb_and_pause_hooks()
    if ark.ui and ark.ui.csb and ark.ui.csb.on_load then
        safe_call(ark.ui.csb.on_load, "Character", function(_, root)
            if is_valid_node(root) then
                patch_character_stats_labels(root)
            end
        end, 50)
    end

    if ark.ui and ark.ui.on_pause_overlay then
        safe_call(ark.ui.on_pause_overlay, function(pause_root)
            if not is_valid_node(pause_root) then return end
            local ox, oy, vw, vh = get_vis()
            -- Avoid duplicate cats on Pause! If in-game corner chibi is already shown, switch it to panic instead of spawning a 2nd cat.
            if cfg.ingame_chibi == 0 and is_valid_node(state.overlay.ingame_chibi) then
                safe_call(ark.ui.set_sprite_texture, state.overlay.ingame_chibi, "gemini/chibi/panic.png")
                state.ingame_mood = "panic"
                state.ingame_mood_until = state.clock + 2.5
            else
                local ok_c, ch = safe_call(ark.ui.create_sprite, pause_root, "gemini/chibi/panic.png", 80)
                if ok_c and is_valid_node(ch) then
                    safe_call(ark.ui.size_sprite, ch, 100.0, 100.0)
                    safe_call(ark.ui.set_pos, ch, ox + 64.0, oy + 64.0)
                end
            end
            local msg = (cfg.meme_mode == 0)
                and "暂停中 · 并不是因为你错了，而是谱面太卷了！深呼吸喵~"
                or "暂停中 · 稍作休整，星穹静候归来"
            local ok_l, lbl = safe_call(ark.ui.create_label, pause_root, msg, 0.64, 81)
            if ok_l and is_valid_node(lbl) then
                if ark.ui.set_anchor then safe_call(ark.ui.set_anchor, lbl, 0.5, 0.5) end
                safe_call(ark.ui.set_pos, lbl, ox + vw * 0.50, oy + vh * 0.12)
                safe_call(ark.ui.set_color, lbl, 240, 234, 255)
            end
        end)
    end
end

-- ============================================================================
-- 8. Settings UI Registration (Mod Manager Private Config + Native Settings)
-- ============================================================================
local function register_settings_ui()
    if not ark.settings then return end
    local cat = "gemini_theme"
    safe_call(ark.settings.add_category, cat, "Gemini 极其星穹", 10)
    safe_call(ark.settings.add_toggle, "meme_mode", cat, "文案风格与梗密度",
        "切换满血极其猫玩梗文案或优雅星穹文案", {"满血极其猫", "优雅星穹"}, cfg.meme_mode)
    safe_call(ark.settings.add_toggle, "partner_mode", cat, "动态搭档模式 (光 -> Gemini娘)",
        "切换通常动态立绘、觉醒星穹动态立绘或静态立绘", {"动态立绘(通常)", "动态立绘(觉醒)", "静态立绘"}, cfg.partner_mode)
    safe_call(ark.settings.add_toggle, "tap_voice", cat, "极其猫原声点击语音",
        "点击主菜单/选歌星辰按钮与 Q 版挂件时播放原声语音", {"开启", "关闭"}, cfg.tap_voice)
    safe_call(ark.settings.add_slider, "voice_volume", cat, "搭档语音音量",
        "调节极其猫互动语音的播放音量（范围 0.0 ~ 3.0，支持超额增益）", 0.0, 3.0, cfg.voice_volume)
    safe_call(ark.settings.add_toggle, "menu_chibi", cat, "主菜单看板 Q 版哈基米",
        "在主菜单左下角显示可点击换表情的 Q 版 Gemini 娘", {"显示", "隐藏"}, cfg.menu_chibi)
    safe_call(ark.settings.add_toggle, "ingame_chibi", cat, "游戏内角落加油挂件",
        "在远离轨道的左下角随连击/LOST切换表情，不遮挡判定区", {"开启", "关闭"}, cfg.ingame_chibi)
    safe_call(ark.settings.add_toggle, "note_skin", cat, "音符按键皮肤",
        "单独开关 Gemini 主题的地面/长条 Note 按键贴图（关闭恢复原版按键）", {"开启", "关闭"}, cfg.note_skin)
    safe_call(ark.settings.add_toggle, "song_commentary", cat, "选歌界面哈基米实时锐评",
        "切歌与切换难度时在左下角显示实时星穹锐评", {"开启", "关闭"}, cfg.song_commentary)

    safe_call(ark.settings.on_change, "meme_mode", function(_, opt)
        cfg.meme_mode = tonumber(opt) or 0
        save_storage()
        apply_theme_and_i18n()
        update_songselect_ticker(state.last_song_id, state.last_diff)
    end)
    safe_call(ark.settings.on_change, "partner_mode", function(_, opt)
        cfg.partner_mode = tonumber(opt) or 0
        save_storage()
        refresh_live_partner_binding()
    end)
    safe_call(ark.settings.on_change, "tap_voice", function(_, opt)
        cfg.tap_voice = tonumber(opt) or 0
        save_storage()
        if cfg.tap_voice ~= 0 then stop_current_voice() end
    end)
    safe_call(ark.settings.on_change, "voice_volume", function(_, _opt, fval)
        local val = fval
        if type(val) ~= "number" and ark.settings.get_float then
            local ok_f, cur = safe_call(ark.settings.get_float, "voice_volume")
            if ok_f and type(cur) == "number" then val = cur end
        end
        if type(val) == "number" then
            cfg.voice_volume = math.max(0.0, math.min(3.0, val))
            save_storage()
        end
    end)
    safe_call(ark.settings.on_change, "menu_chibi", function(_, opt)
        cfg.menu_chibi = tonumber(opt) or 0
        save_storage()
        if is_valid_node(state.overlay.chibi_btn) then
            safe_call(ark.ui.set_visible, state.overlay.chibi_btn, (cfg.menu_chibi == 0) and not state.modal_hidden)
        end
    end)
    safe_call(ark.settings.on_change, "ingame_chibi", function(_, opt)
        cfg.ingame_chibi = tonumber(opt) or 0
        save_storage()
    end)
    safe_call(ark.settings.on_change, "note_skin", function(_, opt)
        cfg.note_skin = tonumber(opt) or 0
        save_storage()
        apply_note_skin_mount(true)
    end)
    safe_call(ark.settings.on_change, "song_commentary", function(_, opt)
        cfg.song_commentary = tonumber(opt) or 0
        save_storage()
        local vis = (cfg.song_commentary == 0) and (not state.modal_hidden)
        if is_valid_node(state.overlay.ticker_bg) then safe_call(ark.ui.set_visible, state.overlay.ticker_bg, vis) end
        if is_valid_node(state.overlay.ticker_lbl) then safe_call(ark.ui.set_visible, state.overlay.ticker_lbl, vis) end
    end)
end

-- ============================================================================
-- 9. Lifecycle, SongSelect, Note Judgement & Per-Frame Animation Loop
-- ============================================================================
register_voice_resolver()
register_settings_ui()
apply_note_skin_mount(false)
apply_theme_and_i18n()
register_csb_and_pause_hooks()

-- Also attempt immediate Live-Art binding on load (covers runtime mod hot-reload after GL is already ready!)
refresh_live_partner_binding()

if ark.events and ark.events.on_gl_ready then
    safe_call(ark.events.on_gl_ready, function()
        apply_theme_and_i18n()
        refresh_live_partner_binding()
        -- Preload signature quick-response clips
        if ark.audio and ark.audio.preload_sfx_file then
            safe_call(ark.audio.preload_sfx_file, resolve_voice_playback_path(VOICE_BANK.jiqi_burst.vpath))
            safe_call(ark.audio.preload_sfx_file, resolve_voice_playback_path(VOICE_BANK.core.vpath))
        end
    end)
end

local PRIMARY_SCENES = {
    start = true,
    mainmenu = true,
    songselect = true,
    game = true,
    results = true,
}

local function has_live_overlay_nodes()
    for _, h in pairs(state.overlay) do
        if is_valid_node(h) then return true end
    end
    return false
end

local function ensure_scene_mounted(scene_name, root, source)
    if not is_valid_node(root) then return end
    local kind = normalize_scene_kind(scene_name)

    -- Sub-dialogs (e.g., PartnerSelectDialog) patch labels & hide MainMenu overlays cleanly without destroying them!
    if kind == "partner" then
        patch_character_stats_labels(root)
        if state.active_scene == "mainmenu" then
            table.insert(state.modal_nodes, root)
            sync_mainmenu_modal_visibility()
        elseif state.active_scene == "songselect" then
            table.insert(state.modal_nodes, root)
            sync_songselect_overlay_visibility()
        end
        return
    end

    -- Track other native modal sublayers (SettingsLayerV2, DialogLayerV2, etc.) when MainMenu/SongSelect is open
    if not PRIMARY_SCENES[kind] then
        local sl = tostring(scene_name or ""):lower()
        if sl:find("dialog") or sl:find("settings") or sl:find("network") or sl:find("filter") then
            if state.active_scene == "mainmenu" then
                table.insert(state.modal_nodes, root)
                sync_mainmenu_modal_visibility()
            elseif state.active_scene == "songselect" then
                table.insert(state.modal_nodes, root)
                sync_songselect_overlay_visibility()
            end
        end
        return
    end

    -- If already mounted for this exact scene root, refresh deferred hooks without duplicating nodes
    if state.mounted_root == root and state.mounted_kind == kind and has_live_overlay_nodes() then
        if source == "scene_init" then
            if kind == "mainmenu" then
                state.logged_mm_tree = false
                log_mainmenu_tree_once(root)
            end
            if kind == "mainmenu" or kind == "songselect" then
                attach_fallback_partner_animator(root)
            end
            if kind == "songselect" and ark.song_select and ark.song_select.get_selection then
                local ok_s, sel = safe_call(ark.song_select.get_selection)
                if ok_s and type(sel) == "table" then
                    update_songselect_ticker(sel.song_id, sel.difficulty)
                end
            end
        end
        if kind == "results" then
            refresh_results_overlay(nil, true)
        end
        return
    end

    clear_scene_overlays()
    state.active_scene = kind
    state.scene_root = root
    state.mounted_root = root
    state.mounted_kind = kind

    if kind == "start" then
        mount_start_overlay(root)
    elseif kind == "mainmenu" then
        mount_mainmenu_overlay(root)
    elseif kind == "songselect" then
        mount_songselect_overlay(root)
    elseif kind == "game" then
        mount_game_overlay(root)
    elseif kind == "results" then
        mount_results_overlay(root)
    end

    if ark.log then
        pcall(ark.log, "info", string.format(
            "[GeminiTheme] Mounted %s overlays via %s (scene=%s root=%s)",
            kind, tostring(source), tostring(scene_name), tostring(root)
        ))
    end
end

if ark.events and ark.events.on_scene_init then
    safe_call(ark.events.on_scene_init, function(scene_name, root)
        ensure_scene_mounted(scene_name, root, "scene_init")
    end)
end

if ark.events and ark.events.on_scene_enter then
    safe_call(ark.events.on_scene_enter, function(scene_name, root)
        ensure_scene_mounted(scene_name, root, "scene_enter")
    end, { priority = 120 })
end

if ark.events and ark.events.on_scene_exit then
    safe_call(ark.events.on_scene_exit, function(scene_name, root)
        -- Only clear when the currently mounted top-level scene itself exits!
        -- Prevents sublayer exits (TopBar/PauseLayer) or previous-scene TransitionScene exits from wiping new overlays.
        if type(root) == "number" and root > 0 and root == state.scene_root then
            clear_scene_overlays()
            state.active_scene = ""
            state.scene_root = 0
        elseif state.active_scene == "mainmenu" and type(root) == "number" and root > 0 then
            for i = #state.modal_nodes, 1, -1 do
                if state.modal_nodes[i] == root then
                    table.remove(state.modal_nodes, i)
                end
            end
            sync_mainmenu_modal_visibility()
        end
    end, { priority = 120 })
end

if ark.song_select and ark.song_select.on_selection_changed then
    safe_call(ark.song_select.on_selection_changed, function(sel)
        if type(sel) == "table" then
            update_songselect_ticker(sel.song_id, sel.difficulty)
        end
    end)
end

if ark.play and ark.play.on_result then
    safe_call(ark.play.on_result, function(res)
        if type(res) == "table" then
            state.last_play_result = res
            if state.active_scene == "results" then
                refresh_results_overlay(res, true)
            end
        end
    end)
end

if ark.events and ark.events.on_note_judged then
    safe_call(ark.events.on_note_judged, function(judge_type)
        if state.active_scene ~= "game" then return end
        local ch = state.overlay.ingame_chibi
        if not is_valid_node(ch) then return end

        local is_lost = (judge_type == (ark.JUDGE_LOST or 3))
        if is_lost then
            state.ingame_combo = 0
            state.ingame_last_milestone = 0
            if state.ingame_mood ~= "panic" then
                state.ingame_mood = "panic"
                safe_call(ark.ui.set_sprite_texture, ch, "gemini/chibi/panic.png")
                if ark.fx and ark.fx.shake then
                    safe_call(ark.fx.shake, ch, 5.0, 0.22)
                end
            end
            state.ingame_mood_until = state.clock + 1.4
        else
            state.ingame_combo = state.ingame_combo + 1
            if state.ingame_combo >= 50 and (state.ingame_combo % 50 == 0) and state.ingame_combo > state.ingame_last_milestone then
                state.ingame_last_milestone = state.ingame_combo
                state.ingame_mood = "cheer"
                safe_call(ark.ui.set_sprite_texture, ch, "gemini/chibi/cheer.png")
                if ark.fx and ark.fx.scale then
                    local sc = state.btn_scales.ingame_chibi or { sx = 1.0, sy = 1.0 }
                    safe_call(ark.fx.cancel_node, ch)
                    safe_call(ark.ui.set_scale, ch, sc.sx * 1.16, sc.sy * 1.16)
                    safe_call(ark.fx.scale, ch, sc.sx, sc.sy, 0.25, "out_back", 0.0)
                end
                state.ingame_mood_until = state.clock + 2.2
            end
        end
    end)
end

if ark.events and ark.events.on_frame then
    safe_call(ark.events.on_frame, function(dt)
        local step = (type(dt) == "number" and dt > 0.0 and dt < 0.25) and dt or 0.016
        state.clock = state.clock + step
        local t = state.clock

        -- 0. Sync MainMenu modal dialog visibility (zero bleed-through / click-through!) & SongSelect live selection poll
        if state.active_scene == "mainmenu" then
            state.modal_check_accum = state.modal_check_accum + step
            if state.modal_check_accum >= 0.10 then
                state.modal_check_accum = 0.0
                sync_mainmenu_modal_visibility()
            end
        elseif state.active_scene == "songselect" then
            state.modal_check_accum = state.modal_check_accum + step
            if state.modal_check_accum >= 0.10 then
                state.modal_check_accum = 0.0
                sync_songselect_overlay_visibility()
            end
            if cfg.song_commentary == 0 then
                state.song_poll_accum = state.song_poll_accum + step
                if state.song_poll_accum >= 0.25 then
                    state.song_poll_accum = 0.0
                    if ark.song_select and ark.song_select.get_selection then
                        local ok_s, sel = safe_call(ark.song_select.get_selection)
                        if ok_s and type(sel) == "table" then
                            local sid = tostring(sel.song_id or "")
                            local diff = tonumber(sel.difficulty)
                            if (sid ~= "" and sid ~= state.last_song_id) or (diff ~= nil and diff ~= state.last_diff) then
                                update_songselect_ticker(sid, diff)
                            end
                        end
                    end
                end
            end
        end

        -- 1. Gentle floating & twinkling ambient 4-point Gemini sparkles
        for i = 1, #state.sparkles do
            local sp = state.sparkles[i]
            if is_valid_node(sp.h) then
                local ph = sp.phase
                local dy = math.sin(t * 1.45 + ph) * 8.0
                local dx = math.cos(t * 0.95 + ph) * 5.0
                local pulse = sp.sc * (0.92 + 0.14 * math.sin(t * 2.2 + ph))
                local op = math.floor(150 + 85 * (0.5 + 0.5 * math.sin(t * 1.9 + ph)))
                safe_call(ark.ui.set_pos, sp.h, sp.bx + dx, sp.by + dy)
                safe_call(ark.ui.set_scale, sp.h, pulse, pulse)
                safe_call(ark.ui.set_rotation, sp.h, math.sin(t * 0.8 + ph) * 14.0)
                safe_call(ark.ui.set_opacity, sp.h, op)
            end
        end

        -- 2. Pure-Lua breathing & tap-bounce fallback animator when native LiveArt isn't driving partner
        if is_valid_node(state.fallback_partner_node) then
            local breath = math.sin(t * 2.26)
            local bounce_y = 0.0
            local bounce_s = 0.0
            if state.fallback_bounce > 0.01 then
                bounce_y = math.sin(state.fallback_bounce * math.pi) * 18.0
                bounce_s = math.sin(state.fallback_bounce * math.pi) * 0.035
                state.fallback_bounce = math.max(0.0, state.fallback_bounce - step * 2.8)
            end
            safe_call(ark.ui.set_pos, state.fallback_partner_node,
                state.fallback_base_x,
                state.fallback_base_y + breath * 5.5 + bounce_y)
            safe_call(ark.ui.set_scale, state.fallback_partner_node,
                state.fallback_base_sx * (1.0 + bounce_s),
                state.fallback_base_sy * (1.0 + breath * 0.009 + bounce_s))
            safe_call(ark.ui.set_rotation, state.fallback_partner_node, math.sin(t * 1.45) * 0.9)
        end

        -- 3. Auto-hide speech bubble cleanly
        if state.bubble_hide_at > 0.0 and t >= state.bubble_hide_at then
            state.bubble_hide_at = -1.0
            if is_valid_node(state.overlay.bubble_bg) then
                if ark.fx and ark.fx.fade then
                    safe_call(ark.fx.fade, state.overlay.bubble_bg, 245, 0, 0.30, "out_quad", 0.0)
                    if is_valid_node(state.overlay.bubble_lbl) then
                        safe_call(ark.fx.fade, state.overlay.bubble_lbl, 255, 0, 0.30, "out_quad", 0.0)
                    end
                else
                    safe_call(ark.ui.set_visible, state.overlay.bubble_bg, false)
                    if is_valid_node(state.overlay.bubble_lbl) then
                        safe_call(ark.ui.set_visible, state.overlay.bubble_lbl, false)
                    end
                end
            end
        end

        -- 4. Auto-clean fallback cut-in banner
        if state.cutin_hide_at > 0.0 and t >= state.cutin_hide_at then
            clear_cutin()
        end

        -- 5. Reset in-game corner chibi mood back to calm thinking after reaction expires
        if state.ingame_mood_until > 0.0 and t >= state.ingame_mood_until then
            state.ingame_mood_until = -1.0
            if is_valid_node(state.overlay.ingame_chibi) and state.ingame_mood ~= "thinking" then
                state.ingame_mood = "thinking"
                safe_call(ark.ui.set_sprite_texture, state.overlay.ingame_chibi, "gemini/chibi/thinking.png")
            end
        end
    end)
end

if ark.log then
    pcall(ark.log, "info", "[GeminiTheme] ark.theme.gemini_hakimi v2.0.0 loaded cleanly (stdlib=" ..
        tostring(ok_ev and ok_lp and ok_tk) .. ")!")
end
