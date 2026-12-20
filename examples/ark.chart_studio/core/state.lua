-- =============================================================================
-- core/state.lua — Persistent studio registry, settings mirror, & runtime state
-- =============================================================================

local utils = require("core.utils")

local M = {}

M.MOD_ID = "ark.chart_studio"
M.REGISTRY_FILE = "studio_registry_v1.json"
M.KV_FALLBACK_KEY = "studio_registry_v1"
M.SCENE_LOCAL_NAME = "studio"
M.SCENE_TYPE = "ark.chart_studio:studio"

M.ENTRY_MODE = {
    HIJACK_PLAY = 0,     -- Take over Play -> open isolated standalone Studio scene
    DISABLED = 1,        -- Disable custom entry, use native SongSelectScene
}

local DEFAULT_PACK_SECTIONS = { "arcaea", "mainstory", "mainstory2", "sidestory", "collab", "variety" }

local function default_persisted()
    return {
        schema_version = 1,
        packs = {},                  -- pack_id -> pack record
        songs = {},                  -- song_id -> song record
        hidden_official_packs = {},  -- pack_id -> true
        pack_order = {},             -- ordered array of pack_ids (synced to vanilla PackList)
        favorites = {},              -- song_id -> true
        tags = {},                   -- song_id -> { tag1, tag2 }
        incomplete_queue = {},       -- list of incomplete import drafts awaiting user completion
        ui = {
            scope = "all",           -- "all" | "custom" | "official" | "favorites" | "hidden"
            section = "all",         -- "all" | "custom" | "arcaea" | "mainstory" | ...
            sort_key = "title",      -- "title" | "artist" | "bpm" | "rating" | "date" | "score"
            sort_asc = true,
            side_filter = -1,        -- -1 = all, 0..3
            min_rating = 0,
            max_rating = 20,
            search_query = "",
            last_pack_id = "__all__",
            last_song_id = "",
            last_diff = 2,
            phone_tab = "songs",     -- "packs" | "songs" on compact screens
            web_theme = "light",     -- "light" | "dark"
            web_lang = "zh",         -- "zh" | "en"
            web_sfx = "auto",        -- "auto" | "crystal" | "native" | "off"
            web_sfx_volume = 75,     -- 0..100 adjustable UI SFX volume
            dock_shortcuts = nil,    -- nil => default [Gameplay, Replay]; user-configurable array of { id, kind, mod_id, alias }
            topbar_prefs = {
                section_tabs = true,
                quick_strip = true,
                search = true,
                import_btn = true,
                theme_btn = true,
                lang_btn = true,
                vanilla_btn = true,
                song_filters = true,
                pack_mod_dock = true,
                song_mod_dock = true,
            },
        },
    }
end

M.data = default_persisted()
M.dirty = false
M.dirty_since = 0

M.settings = {
    entry_mode = M.ENTRY_MODE.HIJACK_PLAY,
    auto_preview_bgm = true,
    show_hidden_in_studio = true,
    default_pack_section = "arcaea",
    watch_dropzone = true,
    import_unknown_files = true,
    score_policy = "local_only",
    compact_density = false,
    enable_mod_dock = true,
}

M.runtime = {
    host_caps = nil,
    gl_ready = false,
    bootstrapped = false,
    current_scene = "",
    current_scene_root = 0,
    studio_open = false,
    studio_host_mode = nil,          -- "custom_scene" | "song_select_takeover"
    studio_origin_scene = "",        -- "SongSelectScene" | "MainMenuScene" | ...
    native_passthrough = false,      -- true when user clicked "切回原生" inside Studio
    return_to_studio_scene = false,  -- auto-reopen after play/results
    pending_open_studio_at = 0,      -- ms timestamp for deferred pushScene after TransitionFade
    pending_launch = nil,            -- value-only target awaiting the original scene
    active_modal = nil,              -- nil | "import" | "visibility" | "mod_settings" | "ext_*" | "conflicts" | "editor" | "confirm"
    editor_context = nil,            -- { kind="song"|"pack"|"incomplete", id=..., draft=... }
    toast_text = "",
    toast_until = 0,
    toast_last_rendered = "",
    dropzone_path = "",
    dropzone_watch_id = 0,
    dropzone_pending_count = 0,
    conflicts = {},                  -- populated by bridge/conflicts.lua
    extensions = {},                 -- populated by bridge/extensions.lua
    dock_items = {},                 -- populated by bridge/mod_dock.lua
    import_busy = false,
    import_status = "",
    import_progress = 0,
    pending_import_plan = nil,       -- { id, plan, opts, source_label, preview }
    catalog_revision_seen = -1,
    frame_queue = utils.new_frame_queue(1.2),
}

local function merge_defaults(dst, src)
    if type(src) ~= "table" then return dst end
    for k, v in pairs(src) do
        if type(v) == "table" and type(dst[k]) == "table" then
            merge_defaults(dst[k], v)
        else
            dst[k] = v
        end
    end
    return dst
end

-- Detect optional 3.2.1+ host APIs at runtime so Chart Studio cleanly disables
-- new features and falls back to 3.2.0-beta paths when running on older loaders.
function M.detect_host_capabilities(force_refresh)
    if M.runtime.host_caps and not force_refresh then
        return M.runtime.host_caps
    end
    local caps = {
        isolated_native_scores = false,
        native_isolated_scores_hooked = false,
        migrate_custom_st3 = false,
        vfs_exists = false,
        lenient_json = false,
        zip_max_entries_opt = false,
    }
    if ark and ark.catalog and type(ark.catalog.get_score_isolation_status) == "function" then
        local ok, st = pcall(ark.catalog.get_score_isolation_status)
        if ok and type(st) == "table" then
            caps.isolated_native_scores = true
            caps.native_isolated_scores_hooked = (st.native_isolated_scores_hooked == true)
        end
    end
    if ark and ark.history and type(ark.history.migrate_custom_st3_to_offline) == "function" then
        caps.migrate_custom_st3 = true
    end
    if ark and ark.vfs and type(ark.vfs.exists) == "function" then
        caps.vfs_exists = true
    end
    if ark and ark.json and type(ark.json.decode_lenient) == "function" then
        caps.lenient_json = true
    end
    if ark and ark.platform and type(ark.platform.capabilities) == "function" then
        local ok, pc = pcall(ark.platform.capabilities)
        if ok and type(pc) == "table" then
            caps.platform = pc
        end
    end
    caps.zip_max_entries_opt = caps.vfs_exists or caps.lenient_json or caps.isolated_native_scores
    M.runtime.host_caps = caps
    return caps
end

function M.refresh_settings()
    local caps = M.detect_host_capabilities(true)
    if not ark or not ark.settings then
        M.settings.score_policy = caps.isolated_native_scores and "isolated_native" or "local_only"
        return M.settings
    end
    local function get_opt(key, def_num)
        if ark.settings.get_option then
            local ok, v = pcall(ark.settings.get_option, key)
            if ok and v ~= nil then return v end
        end
        return def_num
    end
    local function get_bool(key, def_bool)
        local v = get_opt(key, def_bool and 1 or 0)
        if type(v) == "boolean" then return v end
        if type(v) == "number" then return v ~= 0 end
        return def_bool
    end

    local mode_raw = get_opt("entry_mode", 0)
    if type(mode_raw) == "number" then
        M.settings.entry_mode = (math.floor(mode_raw) >= 1) and M.ENTRY_MODE.DISABLED or M.ENTRY_MODE.HIJACK_PLAY
    elseif type(mode_raw) == "string" then
        if mode_raw:find("原生", 1, true) or mode_raw:find("关闭", 1, true) then
            M.settings.entry_mode = M.ENTRY_MODE.DISABLED
        else
            M.settings.entry_mode = M.ENTRY_MODE.HIJACK_PLAY
        end
    end

    M.settings.auto_preview_bgm = get_bool("auto_preview_bgm", true)
    M.settings.show_hidden_in_studio = get_bool("show_hidden_in_studio", true)
    M.settings.watch_dropzone = get_bool("watch_dropzone", true)
    M.settings.import_unknown_files = get_bool("import_unknown_files", true)
    M.settings.compact_density = get_bool("compact_density", false)
    M.settings.enable_mod_dock = get_bool("enable_mod_dock", true)

    local sec_raw = get_opt("default_pack_section", 0)
    if type(sec_raw) == "number" then
        M.settings.default_pack_section = DEFAULT_PACK_SECTIONS[math.floor(sec_raw) + 1] or "arcaea"
    elseif type(sec_raw) == "string" and sec_raw ~= "" then
        M.settings.default_pack_section = sec_raw
    end

    local pol_raw = get_opt("score_policy", 0)
    if type(pol_raw) == "number" then
        local idx = math.floor(pol_raw)
        if idx == 1 then
            M.settings.score_policy = "not_saved"
        elseif idx == 2 then
            M.settings.score_policy = "local_only"
        else
            -- Default option 0: zero-pollution native isolated scores on 3.2.1+,
            -- gracefully disabled and degraded to legacy local_only on 3.2.0-beta.
            M.settings.score_policy = caps.isolated_native_scores and "isolated_native" or "local_only"
        end
    elseif type(pol_raw) == "string" then
        if pol_raw:find("not_saved", 1, true) or pol_raw:find("不保存", 1, true) then
            M.settings.score_policy = "not_saved"
        elseif pol_raw:find("local_only", 1, true) or pol_raw:find("仅本地", 1, true) then
            M.settings.score_policy = "local_only"
        else
            M.settings.score_policy = caps.isolated_native_scores and "isolated_native" or "local_only"
        end
    end

    return M.settings
end

function M.load()
    M.data = default_persisted()
    if not ark or not ark.storage then return false end

    local raw = nil
    if ark.storage.read_file then
        local ok, txt = pcall(ark.storage.read_file, M.REGISTRY_FILE)
        if ok and type(txt) == "string" and txt ~= "" then
            raw = txt
        end
    end
    if not raw and ark.storage.get then
        local ok, txt = pcall(ark.storage.get, M.KV_FALLBACK_KEY, "")
        if ok and type(txt) == "string" and txt ~= "" then
            raw = txt
        end
    end

    if raw then
        local parsed = utils.json_decode(raw)
        if type(parsed) == "table" then
            M.data.schema_version = parsed.schema_version or 1
            if type(parsed.packs) == "table" then M.data.packs = parsed.packs end
            if type(parsed.songs) == "table" then M.data.songs = parsed.songs end
            if type(parsed.hidden_official_packs) == "table" then
                M.data.hidden_official_packs = parsed.hidden_official_packs
            end
            if type(parsed.pack_order) == "table" then
                M.data.pack_order = parsed.pack_order
            end
            if type(parsed.favorites) == "table" then M.data.favorites = parsed.favorites end
            if type(parsed.tags) == "table" then M.data.tags = parsed.tags end
            if type(parsed.incomplete_queue) == "table" then
                M.data.incomplete_queue = parsed.incomplete_queue
            end
            if type(parsed.ui) == "table" then
                merge_defaults(M.data.ui, parsed.ui)
            end
        end
    end
    M.dirty = false
    return true
end

-- Convert any sparse integer-keyed tables (e.g. aff_files = { [0]="0.aff", [2]="2.aff" })
-- into JSON-safe string-keyed objects so strict ark.json.encode NEVER rejects persistence!
local function sanitize_for_json(v, seen, budget)
    local vt = type(v)
    if vt == "string" or vt == "boolean" then
        return v
    elseif vt == "number" then
        if v ~= v or v == math.huge or v == -math.huge then return 0 end
        return v
    elseif vt ~= "table" then
        return nil
    end
    seen = seen or {}
    if seen[v] then return nil end
    seen[v] = true
    if budget then
        budget.steps = budget.steps + 1
        if budget.steps % 128 == 0 then utils.yield_checkpoint() end
    end

    local count = 0
    local max_i = 0
    local is_seq = true
    for k, _ in pairs(v) do
        count = count + 1
        if type(k) == "number" and math.type(k) == "integer" and k >= 1 then
            if k > max_i then max_i = k end
        else
            is_seq = false
        end
    end

    local out = {}
    if is_seq and count > 0 and max_i == count then
        for i = 1, count do
            out[i] = sanitize_for_json(v[i], seen, budget)
        end
    else
        for k, val in pairs(v) do
            local sv = sanitize_for_json(val, seen, budget)
            if sv ~= nil then
                local sk = (type(k) == "string") and k or tostring(k)
                out[sk] = sv
            end
        end
    end
    seen[v] = nil
    return out
end

local saving_in_progress = false

function M.save(immediate)
    if not immediate then
        M.dirty = true
        M.dirty_since = utils.now_ms()
        return true
    end
    if saving_in_progress then
        M.dirty = true
        M.dirty_since = utils.now_ms()
        return true
    end
    M.dirty = false
    if not ark or not ark.storage then return false end
    saving_in_progress = true
    -- Fast path: ark.json.encode runs natively in C++ and strictly rejects sparse integer keys
    -- or non-finite floats; only fall back to Lua table sanitization when strictly needed!
    local encoded = utils.json_encode(M.data)
    if not encoded then
        encoded = utils.json_encode(sanitize_for_json(M.data, nil, { steps = 0 }))
    end
    saving_in_progress = false
    if not encoded then
        if ark and ark.log then
            ark.log("error", "[ChartStudio] Failed to JSON-encode studio_registry_v1.json!")
        end
        return false
    end

    if ark.storage.write_file then
        local ok, wrote = pcall(ark.storage.write_file, M.REGISTRY_FILE, encoded)
        if ok and wrote then return true end
    end
    if ark.storage.set then
        pcall(ark.storage.set, M.KV_FALLBACK_KEY, encoded)
        if ark.storage.save then pcall(ark.storage.save) end
        return true
    end
    return false
end

function M.flush_if_dirty()
    if not M.dirty or saving_in_progress then return false end
    if (utils.now_ms() - M.dirty_since) >= 400 then
        M.save(true)
        return true
    end
    return false
end

function M.notify(msg, duration_sec)
    M.runtime.toast_text = tostring(msg or "")
    M.runtime.toast_until = utils.now_ms() + math.floor((duration_sec or 2.8) * 1000)
    if ark and ark.log then
        ark.log("[ChartStudio] " .. M.runtime.toast_text)
    end
    if ark and ark.platform and ark.platform.show_toast then
        pcall(ark.platform.show_toast, M.runtime.toast_text, (duration_sec or 2.8) > 3.5 and "long" or "short")
    end
end

return M
