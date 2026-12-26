-- =============================================================================
-- catalog/store.lua — Custom Pack/Song LiveCatalog persistence, chunked startup
-- restoration, official pack hiding sync, editing, asset patching & undo.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local theme = require("core.theme")

local M = {}

M.CUSTOM_CATEGORY_ID = "chart_studio"
M.DEFAULT_PACK_ID = "chart_studio_custom"
M.mutation_counter = 0

local function bump_mutation()
    M.mutation_counter = M.mutation_counter + 1
end

-- Check if a pack_id belongs to the vanilla/official game catalog
function M.is_official_pack(pack_id)
    if type(pack_id) ~= "string" or pack_id == "" then return false end
    if pack_id == "base" or pack_id == "single" or pack_id == "favorite" then return true end
    if state.data.packs[pack_id] then return false end
    if ark and ark.catalog and ark.catalog.get_pack then
        local ok, p = pcall(ark.catalog.get_pack, pack_id)
        if ok and p then
            return not p.is_custom
        end
    end
    return false
end

function M.is_official_song(song_id)
    if type(song_id) ~= "string" or song_id == "" then return false end
    if state.data.songs[song_id] then return false end
    if ark and ark.catalog and ark.catalog.get_song then
        local ok, s = pcall(ark.catalog.get_song, song_id)
        if ok and s then
            return not s.is_custom
        end
    end
    return false
end

function M.ensure_custom_category()
    if not ark or not ark.catalog or not ark.catalog.define_custom_category then return end
    pcall(ark.catalog.define_custom_category, M.CUSTOM_CATEGORY_ID, {
        title = "星曜工坊",
        title_localized = {
            en = "Chart Studio",
            ["zh-Hans"] = "星曜工坊",
            ["zh-Hant"] = "星曜工坊",
            ja = "Chart Studio",
        },
        order = 10,
        accent_color = "#6CE4FF",
    })
end

function M.apply_score_policy()
    if not ark or not ark.catalog or not ark.catalog.set_custom_score_policy then return end
    local caps = state.detect_host_capabilities()
    local pol = state.settings.score_policy or (caps.isolated_native_scores and "isolated_native" or "local_only")
    if pol == "isolated_native" and not caps.isolated_native_scores then
        pol = "local_only"
    end
    pcall(ark.catalog.set_custom_score_policy, pol)
end

-- Pure-Lua + 3.2.0-compatible pack cover format guard:
-- Native Arcaea (Cocos2d-x) ONLY supports PNG and JPEG pack covers; feeding GIF/WebP/SVG
-- into hot_register_pack / set_pack_cover causes a native crash when returning to SongSelect!
local NATIVE_PACK_IMAGE_EXT = { png = true, jpg = true, jpeg = true }
local WEBVIEW_PACK_IMAGE_EXT = { png = true, jpg = true, jpeg = true, gif = true, webp = true, svg = true, avif = true }

function M.is_webview_supported_image(path)
    if type(path) ~= "string" or path == "" then return false end
    local ext = utils.ext_lower(path)
    return WEBVIEW_PACK_IMAGE_EXT[ext] == true
end

function M.is_native_supported_image(path)
    if type(path) ~= "string" or path == "" then return false, "empty" end
    local ext = utils.ext_lower(path)
    if not NATIVE_PACK_IMAGE_EXT[ext] then
        return false, "unsupported_ext:" .. tostring(ext)
    end
    -- Use 3.2.0-beta validate_import_media(dir, rel, "image") to reject misnamed GIF/WebP files
    -- (e.g., an animated GIF renamed to cover.png by older Chart Studio versions!).
    if ark and ark.platform and type(ark.platform.validate_import_media) == "function" then
        local dir = utils.dirname(path)
        local base = utils.basename(path)
        if dir ~= "" and base ~= "" then
            local ok_call, info, err = pcall(ark.platform.validate_import_media, dir, base, "image")
            if ok_call then
                if type(info) == "table" and (info.format == "png" or info.format == "jpeg") then
                    return true, info.format
                end
                if info == nil and type(err) == "string" then
                    if err:find("Invalid PNG or JPEG", 1, true) or err:find("Blocked executable", 1, true)
                        or err:find("empty", 1, true) then
                        return false, err
                    end
                end
            end
        end
    end
    return true, (ext == "png") and "png" or "jpeg"
end

-- Resolve a guaranteed native-safe (PNG/JPEG only) pack cover path for Cocos2d-x SongSelect.
-- Returns "" when no native-safe cover is configured (falling back safely to default cover).
function M.resolve_native_pack_cover(rec)
    if type(rec) ~= "table" then return "" end
    if type(rec.native_cover_path) == "string" and rec.native_cover_path ~= "" then
        if M.is_native_supported_image(rec.native_cover_path) then
            return rec.native_cover_path
        end
        return ""
    end
    if rec.native_cover_cleared == true then
        return ""
    end
    if type(rec.cover_path) == "string" and rec.cover_path ~= "" then
        if M.is_native_supported_image(rec.cover_path) then
            return rec.cover_path
        end
    end
    return ""
end

-- Self-heal legacy packs whose cover_path held a GIF/WebP misnamed as .png (from v1.3.1/v1.4.0)
-- so they continue displaying in WebView while never crashing native SongSelect.
local function heal_legacy_non_native_pack_cover(pack_id, rec)
    if type(rec) ~= "table" then return false end
    local src = rec.cover_path
    if type(src) ~= "string" or src == "" then return false end
    if M.is_native_supported_image(src) then return false end

    local changed = false
    if type(rec.native_cover_path) == "string" and rec.native_cover_path ~= ""
        and not M.is_native_supported_image(rec.native_cover_path) then
        rec.native_cover_path = ""
        changed = true
    end
    if (not rec.display_cover_rel or rec.display_cover_rel == "") then
        local data_dir = ark and ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""
        if data_dir ~= "" and ark and ark.platform and ark.platform.copy_import_file then
            local ext = utils.ext_lower(src)
            if not WEBVIEW_PACK_IMAGE_EXT[ext] or ext == "png" or ext == "jpg" or ext == "jpeg" then
                -- Legacy v1.3.1 renamed GIF to cover.png; WebView sniffs GIF cleanly under .gif
                ext = "gif"
            end
            local rel = "pack_display_covers/" .. pack_id .. "/display." .. ext
            local dst = utils.join_path(data_dir, rel)
            local copied = pcall(ark.platform.copy_import_file, src, dst)
            if copied then
                rec.display_cover_rel = rel
                rec.cover_path = dst
                changed = true
            end
        end
    end
    return changed
end

-- Build a valid normalized Arcaea 7.x packlist JSON string
function M.build_pack_json(tbl, fallback_id)
    local obj = type(tbl) == "table" and utils.deep_copy(tbl) or {}
    obj.id = tostring(obj.id or fallback_id or M.DEFAULT_PACK_ID)
    if type(obj.name_localized) ~= "table" then
        obj.name_localized = { en = tostring(obj.name or obj.id) }
    end
    if not obj.name_localized.en or obj.name_localized.en == "" then
        obj.name_localized.en = utils.pick_localized(obj.name_localized, obj.id)
    end
    if type(obj.description_localized) ~= "table" then
        obj.description_localized = { en = "Imported via Chart Studio" }
    end
    if not obj.description_localized.en or obj.description_localized.en == "" then
        obj.description_localized.en = utils.pick_localized(obj.description_localized, "Imported via Chart Studio")
    end
    local sec = tostring(obj.section or "")
    if not theme.VALID_SECTIONS[sec] then
        obj.section = state.settings.default_pack_section or "arcaea"
    end
    if obj.plus_character == nil then obj.plus_character = -1 end
    if obj.custom_banner == nil then obj.custom_banner = true end
    return utils.json_encode(obj), obj
end

-- Ensure default studio custom pack exists when importing loose songs without a pack
function M.ensure_default_pack()
    if state.data.packs[M.DEFAULT_PACK_ID] then
        return M.DEFAULT_PACK_ID
    end
    local ok, err = M.upsert_pack({
        id = M.DEFAULT_PACK_ID,
        name_localized = { en = "Chart Studio", ["zh-Hans"] = "星曜自制谱集" },
        description_localized = { en = "Default custom charts pack", ["zh-Hans"] = "星曜曲库工坊默认自制谱曲包" },
        section = state.settings.default_pack_section or "arcaea",
        after_pack_id = "base",
        custom_category = M.CUSTOM_CATEGORY_ID,
    })
    if not ok and ark and ark.log then
        ark.log("[ChartStudio] Failed creating default pack: " .. tostring(err))
    end
    return M.DEFAULT_PACK_ID
end

-- Register or update a custom pack both live and in persistent storage
function M.upsert_pack(spec, opts)
    opts = opts or {}
    if not ark or not ark.catalog then return false, "catalog unavailable" end
    local pack_id = tostring(spec.id or spec.pack_id or "")
    if pack_id == "" then return false, "pack_id 不能为空" end
    if M.is_official_pack(pack_id) then
        return false, "不能覆盖官方曲包 ID: " .. pack_id
    end

    local raw_obj = spec.pack_obj
    if not raw_obj and type(spec.pack_json) == "string" and spec.pack_json ~= "" then
        raw_obj = utils.json_decode(spec.pack_json)
    end
    if not raw_obj then
        raw_obj = {
            id = pack_id,
            name_localized = spec.name_localized or { en = spec.name or pack_id },
            description_localized = spec.description_localized or { en = spec.description or "Custom Pack" },
            section = spec.section or state.settings.default_pack_section or "arcaea",
            pack_parent = spec.pack_parent,
            plus_character = spec.plus_character or -1,
            custom_banner = spec.custom_banner ~= false,
        }
    end
    local requested_section = tostring((raw_obj and raw_obj.section) or spec.section or "")
    local json_str, norm_obj = M.build_pack_json(raw_obj, pack_id)
    if not json_str then return false, "无法序列化 pack_json" end

    local existing = state.data.packs[pack_id]
    local cover_path = spec.cover_path
    if cover_path == nil and existing then cover_path = existing.cover_path end
    local native_cover_path = spec.native_cover_path
    if native_cover_path == nil and existing then native_cover_path = existing.native_cover_path end
    local display_cover_rel = spec.display_cover_rel
    if display_cover_rel == nil and existing then display_cover_rel = existing.display_cover_rel end
    local native_cover_cleared = (spec.native_cover_cleared ~= nil)
        and (spec.native_cover_cleared == true)
        or (existing and existing.native_cover_cleared == true) or nil

    local safe_native_cover = M.resolve_native_pack_cover({
        cover_path = cover_path,
        native_cover_path = native_cover_path,
        native_cover_cleared = native_cover_cleared,
    })

    local custom_cat = spec.custom_category
    if custom_cat == nil then
        custom_cat = (existing and existing.custom_category) or M.CUSTOM_CATEGORY_ID
    end
    local after_id = spec.after_pack_id ~= nil and spec.after_pack_id or (existing and existing.after_pack_id) or "base"
    local before_id = spec.before_pack_id ~= nil and spec.before_pack_id or (existing and existing.before_pack_id) or ""

    local ok, err
    local live_exists = false
    if ark.catalog.live_status then
        local st = ark.catalog.live_status()
        if st and type(st.custom_packs) == "table" then
            for _, pid in ipairs(st.custom_packs) do
                if pid == pack_id then live_exists = true break end
            end
        end
    end

    if live_exists and ark.catalog.hot_update_pack then
        ok, err = ark.catalog.hot_update_pack(pack_id, {
            pack_json = json_str,
            cover_path = safe_native_cover,
            custom_category = custom_cat,
            after_pack_id = after_id,
            before_pack_id = before_id,
        })
        if not ok then
            ok, err = ark.catalog.hot_register_pack({
                pack_id = pack_id,
                pack_json = json_str,
                cover_path = safe_native_cover,
                custom_category = custom_cat,
                after_pack_id = after_id,
                before_pack_id = before_id,
            })
        end
    else
        ok, err = ark.catalog.hot_register_pack({
            pack_id = pack_id,
            pack_json = json_str,
            cover_path = safe_native_cover,
            custom_category = custom_cat,
            after_pack_id = after_id,
            before_pack_id = before_id,
        })
    end

    if not ok then return false, err or "注册曲包失败" end

    local studio_section = (requested_section ~= "" and requested_section ~= "all" and requested_section ~= "hidden")
        and requested_section
        or (existing and existing.studio_section)
        or norm_obj.section
    local now = utils.now_ms()
    state.data.packs[pack_id] = {
        id = pack_id,
        pack_json = json_str,
        studio_section = studio_section,
        cover_path = cover_path or "",
        display_cover_rel = display_cover_rel or "",
        native_cover_path = safe_native_cover,
        native_cover_cleared = native_cover_cleared,
        store_item_id = spec.store_item_id or (existing and existing.store_item_id) or "",
        custom_category = custom_cat,
        after_pack_id = after_id,
        before_pack_id = before_id,
        created_at = (existing and existing.created_at) or now,
        updated_at = now,
    }
    if not opts.defer_save then
        state.save(true)
    end
    if not opts.defer_refresh then
        bump_mutation()
    end
    return true, norm_obj
end

-- Normalize rating-class keyed asset map ({ [0..4] = "file" } or { ["0".."4"] = "file" })
-- to strictly string-keyed maps so ark.json.encode always serializes cleanly (Lua sparse integer
-- tables such as { [2] = "2.aff" } fail strict JSON object encoding otherwise!).
local function normalize_rc_file_map(tbl)
    if type(tbl) ~= "table" then return nil end
    local out = {}
    local has_any = false
    for k, v in pairs(tbl) do
        local rc = tonumber(k)
        if rc and rc >= 0 and rc <= 4 and type(v) == "string" and v ~= "" then
            out[tostring(math.floor(rc))] = v
            has_any = true
        end
    end
    return has_any and out or nil
end

-- Build live registration spec table from persisted song record
local function make_live_song_spec(rec)
    return {
        song_id = rec.id,
        pack_id = rec.pack_id,
        song_json = rec.song_json,
        directory = rec.directory or "",
        aff_filename = rec.aff_filename or "",
        jacket_filename = rec.jacket_filename or "",
        small_jacket_filename = rec.small_jacket_filename or "",
        audio_filename = rec.audio_filename or "",
        preview_audio_filename = rec.preview_audio_filename or "",
        background_filename = rec.background_filename or "",
        aff_files = rec.aff_files,
        jacket_files = rec.jacket_files,
        small_jacket_files = rec.small_jacket_files,
        audio_files = rec.audio_files,
        background_files = rec.background_files,
        revision = rec.revision or "",
        rating_class = rec.rating_class or 2,
        declared_class_mask = rec.declared_class_mask or 0,
        keep_local_scores = (rec.keep_local_scores ~= false),
    }
end

-- Ensure a persisted custom pack is materialized into native live PackList before referencing it
function M.ensure_pack_live(pack_id)
    if type(pack_id) ~= "string" or pack_id == "" then return false end
    local p = state.data.packs[pack_id]
    if not p or not (ark and ark.catalog and ark.catalog.hot_register_pack) then return false end
    local ok, res = pcall(ark.catalog.hot_register_pack, {
        pack_id = p.id or pack_id,
        pack_json = p.pack_json,
        cover_path = M.resolve_native_pack_cover(p),
        custom_category = p.custom_category or M.CUSTOM_CATEGORY_ID,
        after_pack_id = p.after_pack_id or "base",
        before_pack_id = p.before_pack_id or "",
    })
    return ok and res ~= false
end

-- Prepare a normalized persisted song record without yet saving/registering
local function prepare_stored_song_record(rec)
    local song_id = tostring(rec.id or rec.song_id or "")
    if song_id == "" then return nil, "song_id 不能为空" end
    if M.is_official_song(song_id) then
        return nil, "不能覆盖官方曲目 ID: " .. song_id
    end

    local pack_id = tostring(rec.pack_id or "")
    if pack_id == "" then
        pack_id = M.ensure_default_pack()
    elseif M.is_official_pack(pack_id) then
        if not rec.allow_existing_official_pack then
            pack_id = M.ensure_default_pack()
        end
    elseif not state.data.packs[pack_id] then
        M.upsert_pack({ id = pack_id, name = pack_id }, { defer_save = true, defer_refresh = true })
    else
        M.ensure_pack_live(pack_id)
    end

    local song_obj = type(rec.song_obj) == "table" and utils.deep_copy(rec.song_obj)
        or utils.json_decode(rec.song_json or "")
        or {}
    song_obj.id = song_id
    song_obj.set = pack_id
    local json_str = utils.json_encode(song_obj)
    if not json_str then return nil, "无法序列化 song_json" end

    local existing = state.data.songs[song_id]
    local stored = utils.deep_copy(existing or {})
    stored.id = song_id
    stored.pack_id = pack_id
    stored.song_json = json_str
    stored.store_item_id = rec.store_item_id or stored.store_item_id or ""
    stored.directory = rec.directory or stored.directory or ""
    stored.revision = rec.revision or stored.revision or ""
    stored.aff_filename = rec.aff_filename ~= nil and rec.aff_filename or stored.aff_filename
    stored.jacket_filename = rec.jacket_filename ~= nil and rec.jacket_filename or stored.jacket_filename
    stored.small_jacket_filename = rec.small_jacket_filename ~= nil and rec.small_jacket_filename or stored.small_jacket_filename
    stored.audio_filename = rec.audio_filename ~= nil and rec.audio_filename or stored.audio_filename
    stored.preview_audio_filename = rec.preview_audio_filename ~= nil and rec.preview_audio_filename or stored.preview_audio_filename
    stored.background_filename = rec.background_filename ~= nil and rec.background_filename or stored.background_filename
    stored.aff_files = normalize_rc_file_map(rec.aff_files ~= nil and rec.aff_files or stored.aff_files)
    stored.jacket_files = normalize_rc_file_map(rec.jacket_files ~= nil and rec.jacket_files or stored.jacket_files)
    stored.small_jacket_files = normalize_rc_file_map(rec.small_jacket_files ~= nil and rec.small_jacket_files or stored.small_jacket_files)
    stored.audio_files = normalize_rc_file_map(rec.audio_files ~= nil and rec.audio_files or stored.audio_files)
    stored.background_files = normalize_rc_file_map(rec.background_files ~= nil and rec.background_files or stored.background_files)
    if rec.aff_hashes ~= nil then
        stored.aff_hashes = normalize_rc_file_map(rec.aff_hashes)
    end
    if rec.bg_status ~= nil then
        stored.bg_status = tostring(rec.bg_status)
    end
    if rec.extra_file_count ~= nil then
        stored.extra_file_count = tonumber(rec.extra_file_count) or 0
    end
    if rec.imported_unknown_files ~= nil then
        stored.imported_unknown_files = (rec.imported_unknown_files == true)
    end
    if rec.is_arcpkg ~= nil then
        stored.is_arcpkg = (rec.is_arcpkg == true)
    end
    stored.rating_class = rec.rating_class or stored.rating_class or 2
    stored.declared_class_mask = rec.declared_class_mask or stored.declared_class_mask or 0
    stored.keep_local_scores = (rec.keep_local_scores ~= nil) and rec.keep_local_scores or (stored.keep_local_scores ~= false)
    local now = utils.now_ms()
    stored.created_at = stored.created_at or now
    stored.updated_at = now
    return stored, nil
end

-- Register or update a custom song both live and in persistent storage
function M.upsert_song(rec, is_update, opts)
    opts = opts or {}
    if not ark or not ark.catalog then return false, "catalog unavailable" end
    local stored, perr = prepare_stored_song_record(rec)
    if not stored then return false, perr end
    local song_id = stored.id

    local live_spec = make_live_song_spec(stored)
    local ok, err
    if is_update and ark.catalog.hot_update_song then
        ok, err = ark.catalog.hot_update_song(song_id, live_spec)
        if not ok then
            ok, err = ark.catalog.hot_register_song(live_spec)
        end
    else
        ok, err = ark.catalog.hot_register_song(live_spec)
    end
    if not ok then return false, err or "注册曲目失败" end

    state.data.songs[song_id] = stored
    if not opts.defer_save then
        local saved = state.save(true)
        if not saved and ark and ark.log then
            ark.log("[ChartStudio] WARNING: failed to persist registry after upsert_song(" .. tostring(song_id) .. ")")
        end
    end
    if not opts.defer_refresh then
        bump_mutation()
    end
    return true, stored
end

-- Batch-register newly imported songs via a single hot_register_songs call per chunk
-- (avoids exhausting the C++ 128 MiB retired-index budget) and hot-update overwritten songs.
-- entries = { { rec = ..., is_update = bool }, ... }
function M.upsert_songs_batch(entries, opts)
    opts = opts or {}
    local result = {
        succeeded = {}, -- array of { id, is_update, stored }
        failed = {},    -- array of { id, error }
    }
    if not ark or not ark.catalog then
        for _, item in ipairs(entries or {}) do
            local sid = tostring((item.rec and (item.rec.id or item.rec.song_id)) or "?")
            result.failed[#result.failed + 1] = { id = sid, error = "catalog unavailable" }
        end
        return result
    end

    local new_items = {}
    local update_items = {}
    for _, item in ipairs(entries or {}) do
        local stored, perr = prepare_stored_song_record(item.rec or {})
        if not stored then
            local sid = tostring((item.rec and (item.rec.id or item.rec.song_id)) or "?")
            result.failed[#result.failed + 1] = { id = sid, error = perr or "准备曲目记录失败" }
        elseif item.is_update then
            update_items[#update_items + 1] = stored
        else
            new_items[#new_items + 1] = stored
        end
    end

    -- 1. Register all brand-new / renamed songs in large batches via hot_register_songs
    if #new_items > 0 then
        local CHUNK = 128
        for start_i = 1, #new_items, CHUNK do
            local end_i = math.min(#new_items, start_i + CHUNK - 1)
            local batch_specs = {}
            local by_id = {}
            for i = start_i, end_i do
                local st = new_items[i]
                batch_specs[#batch_specs + 1] = make_live_song_spec(st)
                by_id[st.id] = st
            end
            if ark.catalog.hot_register_songs then
                local ok_call, bres = pcall(ark.catalog.hot_register_songs, batch_specs)
                if ok_call and type(bres) == "table" then
                    local ok_ids = {}
                    for _, sid in ipairs(bres.registered or bres.succeeded or {}) do
                        ok_ids[sid] = true
                        local st = by_id[sid]
                        if st then
                            state.data.songs[sid] = st
                            result.succeeded[#result.succeeded + 1] = { id = sid, is_update = false, stored = st }
                        end
                    end
                    for _, f in ipairs(bres.failed or {}) do
                        local fid = tostring(f.song_id or f.id or "")
                        local ferr = tostring(f.error or "批量注册失败")
                        -- Fallback: if already hot-registered, try hot_update_song
                        if by_id[fid] and ferr:find("already", 1, true) and ark.catalog.hot_update_song then
                            local uok, uerr = ark.catalog.hot_update_song(fid, make_live_song_spec(by_id[fid]))
                            if uok then
                                state.data.songs[fid] = by_id[fid]
                                result.succeeded[#result.succeeded + 1] = { id = fid, is_update = true, stored = by_id[fid] }
                                ok_ids[fid] = true
                            else
                                result.failed[#result.failed + 1] = { id = fid, error = tostring(uerr or ferr) }
                            end
                        else
                            result.failed[#result.failed + 1] = { id = fid, error = ferr }
                        end
                    end
                    for i = start_i, end_i do
                        local st = new_items[i]
                        if not ok_ids[st.id] then
                            local already_failed = false
                            for _, ff in ipairs(result.failed) do
                                if ff.id == st.id then already_failed = true break end
                            end
                            if not already_failed then
                                result.failed[#result.failed + 1] = { id = st.id, error = "未返回注册结果" }
                            end
                        end
                    end
                else
                    -- Fallback to per-song registration if batch call errored
                    for i = start_i, end_i do
                        local st = new_items[i]
                        local ok_s, err_s = ark.catalog.hot_register_song(make_live_song_spec(st))
                        if ok_s then
                            state.data.songs[st.id] = st
                            result.succeeded[#result.succeeded + 1] = { id = st.id, is_update = false, stored = st }
                        else
                            result.failed[#result.failed + 1] = { id = st.id, error = tostring(err_s or "注册失败") }
                        end
                    end
                end
            else
                for i = start_i, end_i do
                    local st = new_items[i]
                    local ok_s, err_s = ark.catalog.hot_register_song(make_live_song_spec(st))
                    if ok_s then
                        state.data.songs[st.id] = st
                        result.succeeded[#result.succeeded + 1] = { id = st.id, is_update = false, stored = st }
                    else
                        result.failed[#result.failed + 1] = { id = st.id, error = tostring(err_s or "注册失败") }
                    end
                end
            end
            utils.yield_checkpoint()
        end
    end

    -- 2. Apply overwrite updates via hot_update_song & invalidate cover/bg caches
    local updated_ids = {}
    for _, st in ipairs(update_items) do
        local live_spec = make_live_song_spec(st)
        local ok_u, err_u
        if ark.catalog.hot_update_song then
            ok_u, err_u = ark.catalog.hot_update_song(st.id, live_spec)
            if not ok_u then
                ok_u, err_u = ark.catalog.hot_register_song(live_spec)
            end
        else
            ok_u, err_u = ark.catalog.hot_register_song(live_spec)
        end
        if ok_u then
            state.data.songs[st.id] = st
            updated_ids[#updated_ids + 1] = st.id
            result.succeeded[#result.succeeded + 1] = { id = st.id, is_update = true, stored = st }
        else
            result.failed[#result.failed + 1] = { id = st.id, error = tostring(err_u or "覆盖更新失败") }
        end
        utils.yield_checkpoint()
    end

    if #updated_ids > 0 and ark.catalog.invalidate then
        pcall(ark.catalog.invalidate, {
            assets = true,
            covers = true,
            song_select = true,
            song_ids = updated_ids,
        })
    end

    if not opts.defer_save then
        state.save(true)
    end
    if not opts.defer_refresh then
        bump_mutation()
    end
    return result
end

function M.bump_mutation()
    bump_mutation()
end

-- Move custom song between custom packs (immediately reflected in native SongSelect!)
function M.move_song(song_id, target_pack_id, opts)
    opts = opts or {}
    local rec = state.data.songs[song_id]
    if not rec then return false, "仅支持移动自制曲目" end
    if not target_pack_id or target_pack_id == "" or M.is_official_pack(target_pack_id) then
        return false, "目标曲包必须是自定义曲包"
    end
    if not state.data.packs[target_pack_id] then
        return false, "目标曲包不存在: " .. tostring(target_pack_id)
    end
    if rec.pack_id == target_pack_id then return true end

    M.ensure_pack_live(target_pack_id)
    local ok, err = ark.catalog.move_custom_song(song_id, target_pack_id)
    if not ok then return false, err or "移动失败" end

    rec.pack_id = target_pack_id
    local obj = utils.json_decode(rec.song_json)
    if type(obj) == "table" then
        obj.set = target_pack_id
        rec.song_json = utils.json_encode(obj) or rec.song_json
    end
    rec.updated_at = utils.now_ms()
    if not opts.defer_save then state.save(true) end
    if not opts.defer_refresh then bump_mutation() end
    return true
end

-- Patch a single asset file inside a custom song's revisioned asset store & hot-update live catalog
-- role: "jacket" | "small_jacket" | "audio" | "preview" | "bg" | "aff"
function M.patch_song_asset(song_id, role, src_path, rating_class)
    local rec = state.data.songs[song_id]
    if not rec then return false, "未找到自制曲记录" end
    if not ark.platform or not ark.platform.store_patch_file then
        return false, "当前运行时不支持 store_patch_file"
    end
    local item_id = rec.store_item_id
    if not item_id or item_id == "" then
        return false, "该曲目未绑定资产库记录，无法热替换文件"
    end

    local rc = tonumber(rating_class)
    local src_ext = utils.ext_lower(src_path or "")
    local img_ext = (src_ext == "png") and "png" or "jpg"
    local rel_target
    if role == "jacket" then
        rel_target = (rc and rc >= 0 and rc <= 4) and (tostring(rc) .. "." .. img_ext) or ("base." .. img_ext)
    elseif role == "small_jacket" then
        rel_target = (rc and rc >= 0 and rc <= 4) and (tostring(rc) .. "_256." .. img_ext) or ("base_256." .. img_ext)
    elseif role == "audio" then
        rel_target = (rc and rc >= 0 and rc <= 4) and (tostring(rc) .. ".ogg") or "base.ogg"
    elseif role == "preview" then
        rel_target = "preview.ogg"
    elseif role == "bg" then
        rel_target = (rc and rc >= 0 and rc <= 4) and ("bg_" .. tostring(rc) .. "." .. img_ext) or ("bg." .. img_ext)
    elseif role == "aff" then
        local diff = (rc and rc >= 0 and rc <= 4) and rc or (rec.rating_class or 2)
        rel_target = tostring(diff) .. ".aff"
    else
        return false, "未知资产类型: " .. tostring(role)
    end

    local patched, err = ark.platform.store_patch_file(state.MOD_ID, item_id, rel_target, src_path)
    if not patched then return false, err or "资产补丁提交失败" end

    rec.directory = patched.root_dir
    rec.revision = patched.revision
    if role == "jacket" then
        if rc and rc >= 0 and rc <= 4 then
            rec.jacket_files = normalize_rc_file_map(rec.jacket_files) or {}
            rec.jacket_files[tostring(math.floor(rc))] = rel_target
        else
            rec.jacket_filename = rel_target
        end
    elseif role == "small_jacket" then
        if rc and rc >= 0 and rc <= 4 then
            rec.small_jacket_files = normalize_rc_file_map(rec.small_jacket_files) or {}
            rec.small_jacket_files[tostring(math.floor(rc))] = rel_target
        else
            rec.small_jacket_filename = rel_target
        end
    elseif role == "audio" then
        if rc and rc >= 0 and rc <= 4 then
            rec.audio_files = normalize_rc_file_map(rec.audio_files) or {}
            rec.audio_files[tostring(math.floor(rc))] = rel_target
        else
            rec.audio_filename = rel_target
        end
    elseif role == "preview" then
        rec.preview_audio_filename = rel_target
    elseif role == "bg" then
        if rc and rc >= 0 and rc <= 4 then
            rec.background_files = normalize_rc_file_map(rec.background_files) or {}
            rec.background_files[tostring(math.floor(rc))] = rel_target
        else
            rec.background_filename = rel_target
        end
    elseif role == "aff" then
        local diff = (rc and rc >= 0 and rc <= 4) and math.floor(rc) or math.floor(rec.rating_class or 2)
        rec.aff_files = normalize_rc_file_map(rec.aff_files) or {}
        rec.aff_files[tostring(diff)] = rel_target
        if ark.platform and ark.platform.sha256_file and patched.root_dir then
            local h = ark.platform.sha256_file(utils.join_path(patched.root_dir, rel_target))
            if type(h) == "string" and h ~= "" then
                rec.aff_hashes = normalize_rc_file_map(rec.aff_hashes) or {}
                rec.aff_hashes[tostring(diff)] = h
            end
        end
    end

    local ok, uerr = M.upsert_song(rec, true)
    if not ok then return false, uerr end

    if ark.catalog.invalidate then
        pcall(ark.catalog.invalidate, {
            assets = true,
            covers = (role == "jacket" or role == "small_jacket" or role == "bg"),
            song_select = true,
            song_ids = { song_id },
        })
    end
    if ark.platform.store_gc then
        pcall(ark.platform.store_gc, state.MOD_ID, item_id)
    end
    state.save(true)
    return true, patched
end

-- Replace a custom pack's cover image with dual-cover safety (100% 3.2.0-beta compatible):
--   target = "auto" (default) | "display" (WebView manager only: GIF/WebP/PNG/JPG/SVG/AVIF)
--                             | "native"  (Vanilla SongSelect only: strictly PNG/JPG)
-- Non-native formats (GIF/WebP/SVG) are NEVER passed to native set_pack_cover / hot_register_pack,
-- eliminating crashes when switching back to vanilla SongSelect or after gameplay results.
function M.patch_pack_cover(pack_id, src_image_path, target)
    local rec = state.data.packs[pack_id]
    if not rec then return false, "仅支持修改自定义曲包封面" end
    if not src_image_path or src_image_path == "" then return false, "图片路径无效" end

    target = tostring(target or "auto")
    if target ~= "display" and target ~= "native" then target = "auto" end

    local src_ext = utils.ext_lower(src_image_path)
    local is_native, native_reason = M.is_native_supported_image(src_image_path)
    local data_dir = ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""

    if target == "native" then
        if not is_native then
            return false, "原生选曲封面仅支持 PNG / JPG 图片（GIF 或 WebP 请设为管理器封面，原因: " .. tostring(native_reason) .. "）"
        end
    else
        local eff_ext = src_ext
        if eff_ext == "" then eff_ext = is_native and "png" or "gif" end
        if not WEBVIEW_PACK_IMAGE_EXT[eff_ext] then
            return false, "不支持的图片格式: ." .. tostring(eff_ext) .. "（支持 GIF / WebP / PNG / JPG / SVG / AVIF）"
        end
    end

    local function save_display_copy()
        local ext = src_ext
        if not WEBVIEW_PACK_IMAGE_EXT[ext] then
            ext = is_native and "png" or "gif"
        elseif not is_native and (ext == "png" or ext == "jpg" or ext == "jpeg") then
            -- Misnamed GIF/WebP with .png/.jpg suffix: store as .gif so WebView MIME & animation flags stay accurate
            ext = "gif"
        end
        if data_dir ~= "" and ark.platform and ark.platform.copy_import_file then
            local rel = "pack_display_covers/" .. pack_id .. "/display." .. ext
            local dst = utils.join_path(data_dir, rel)
            local copied, cerr = ark.platform.copy_import_file(src_image_path, dst)
            if copied then
                return dst, rel
            elseif ark and ark.log then
                ark.log("[ChartStudio] copy_import_file failed for display cover: " .. tostring(cerr))
            end
        end
        return src_image_path, ""
    end

    local function save_native_copy()
        local final_cover = src_image_path
        local ext = (src_ext == "jpg" or src_ext == "jpeg") and src_ext or "png"
        if native_reason == "jpeg" then ext = "jpg" elseif native_reason == "png" then ext = "png" end
        if data_dir ~= "" and ark.platform and ark.platform.copy_import_file then
            local stage_dir = utils.join_path(data_dir, "pack_covers/" .. pack_id)
            local dst_file = utils.join_path(stage_dir, "cover." .. ext)
            local copied, cerr = ark.platform.copy_import_file(src_image_path, dst_file)
            if copied then
                local store_id = "pack_" .. pack_id
                local committed = ark.platform.store_commit and ark.platform.store_commit(state.MOD_ID, store_id, stage_dir)
                if committed and committed.root_dir then
                    final_cover = utils.join_path(committed.root_dir, "cover." .. ext)
                    rec.store_item_id = store_id
                    if ark.platform.store_gc then pcall(ark.platform.store_gc, state.MOD_ID, store_id) end
                else
                    final_cover = dst_file
                end
            elseif ark and ark.log then
                ark.log("[ChartStudio] copy_import_file fallback for native pack cover: " .. tostring(cerr))
            end
        end
        return final_cover
    end

    local display_only = (target == "display") or (target == "auto" and not is_native)
    local out_path = src_image_path
    local msg = "曲包封面已热更新"

    if target == "native" then
        local final_native = save_native_copy()
        local ok, err = ark.catalog.set_pack_cover(pack_id, final_native)
        if not ok then return false, err or "设置原生曲包封面失败" end
        rec.native_cover_path = final_native
        rec.native_cover_cleared = nil
        if not rec.display_cover_rel or rec.display_cover_rel == "" then
            rec.cover_path = final_native
        end
        out_path = final_native
        msg = "原生选曲封面已热更新"
    elseif display_only then
        -- Snapshot any existing valid native PNG/JPG cover BEFORE mutating rec.cover_path!
        local prev_native = M.resolve_native_pack_cover(rec)
        local dst_path, rel_path = save_display_copy()
        rec.cover_path = dst_path
        rec.display_cover_rel = rel_path
        -- Preserve any existing valid PNG/JPG native cover; if none, unmount native VFS cover ("")
        -- via 3.2.0-compatible set_pack_cover(pack_id, "") so Cocos SongSelect never crashes on GIF/WebP!
        rec.native_cover_path = prev_native
        if prev_native == "" and ark.catalog and ark.catalog.set_pack_cover then
            pcall(ark.catalog.set_pack_cover, pack_id, "")
        end
        out_path = dst_path
        if target == "display" then
            msg = "管理器展示封面已更新（原生选曲保持不变）"
        else
            msg = "已设为管理器动态/扩展封面（原生选曲不支持该格式，已自动兜底防闪退）"
        end
    else
        -- target == "auto" and is_native (PNG/JPG): update BOTH manager display and native SongSelect
        local final_native = save_native_copy()
        local ok, err = ark.catalog.set_pack_cover(pack_id, final_native)
        if not ok then return false, err or "设置曲包封面失败" end
        local _, rel_path = save_display_copy()
        rec.native_cover_path = final_native
        rec.native_cover_cleared = nil
        rec.cover_path = final_native
        rec.display_cover_rel = rel_path
        out_path = final_native
        msg = "曲包封面已热更新（管理器与原生选曲已同步）"
    end

    rec.updated_at = utils.now_ms()
    if ark.catalog.invalidate then
        pcall(ark.catalog.invalidate, { covers = true, assets = true, pack_ids = { pack_id } })
    end
    state.save(true)
    bump_mutation()
    return true, {
        path = out_path,
        display_cover_rel = rec.display_cover_rel or "",
        native_cover_path = rec.native_cover_path or "",
        target = target,
        display_only = display_only,
        message = msg,
    }
end

function M.clear_pack_cover(pack_id, target)
    local rec = state.data.packs[pack_id]
    if not rec then return false, "仅支持修改自定义曲包封面" end
    target = tostring(target or "display")
    if target == "native" then
        rec.native_cover_path = ""
        rec.native_cover_cleared = true
        if ark and ark.catalog and ark.catalog.set_pack_cover then
            pcall(ark.catalog.set_pack_cover, pack_id, "")
        end
    else
        rec.display_cover_rel = ""
        rec.cover_path = rec.native_cover_path or ""
    end
    rec.updated_at = utils.now_ms()
    if ark and ark.catalog and ark.catalog.invalidate then
        pcall(ark.catalog.invalidate, { covers = true, assets = true, pack_ids = { pack_id } })
    end
    state.save(true)
    bump_mutation()
    return true
end

-- Delete a custom song from live catalog, persistent registry, and asset store
function M.delete_song(song_id, retain_assets)
    local rec = state.data.songs[song_id]
    if not rec then return false, "仅支持删除自制曲目" end

    local ok, err = ark.catalog.hot_unregister_song(song_id)
    if not ok and err and not tostring(err):find("not hot", 1, true) then
        return false, err
    end

    if not retain_assets and rec.store_item_id and rec.store_item_id ~= "" and ark.platform and ark.platform.store_delete then
        pcall(ark.platform.store_delete, state.MOD_ID, rec.store_item_id)
    end

    state.data.songs[song_id] = nil
    state.data.favorites[song_id] = nil
    state.data.tags[song_id] = nil
    state.save(true)
    bump_mutation()
    return true
end

-- Delete a custom pack with policy: "reject" | "cascade" | "reassign"
function M.delete_pack(pack_id, policy, reassign_pack_id)
    local rec = state.data.packs[pack_id]
    if not rec then return false, "仅支持删除自定义曲包" end
    policy = policy or "reject"

    local member_songs = {}
    for sid, srec in pairs(state.data.songs) do
        if srec.pack_id == pack_id then
            member_songs[#member_songs + 1] = sid
        end
    end

    if #member_songs > 0 then
        if policy == "reject" then
            return false, "曲包内仍有 " .. #member_songs .. " 首曲目，请选择级联删除或迁移曲目"
        elseif policy == "reassign" then
            if not reassign_pack_id or reassign_pack_id == "" or reassign_pack_id == pack_id or not state.data.packs[reassign_pack_id] then
                return false, "请指定有效的目标自定义曲包"
            end
            for idx_m, sid in ipairs(member_songs) do
                if idx_m % 8 == 0 then utils.yield_checkpoint() end
                local mok, merr = M.move_song(sid, reassign_pack_id, { defer_save = true, defer_refresh = true })
                if not mok then return false, merr end
            end
        end
    end

    local cascade = (policy == "cascade")
    local ok, err = ark.catalog.hot_unregister_pack(pack_id, { cascade_songs = cascade })
    if not ok then return false, err or "删除曲包失败" end

    if cascade then
        for idx_c, sid in ipairs(member_songs) do
            if idx_c % 16 == 0 then utils.yield_checkpoint() end
            local srec = state.data.songs[sid]
            if srec and srec.store_item_id and srec.store_item_id ~= "" and ark.platform and ark.platform.store_delete then
                pcall(ark.platform.store_delete, state.MOD_ID, srec.store_item_id)
            end
            state.data.songs[sid] = nil
            state.data.favorites[sid] = nil
            state.data.tags[sid] = nil
        end
    end

    if rec.store_item_id and rec.store_item_id ~= "" and ark.platform and ark.platform.store_delete then
        pcall(ark.platform.store_delete, state.MOD_ID, rec.store_item_id)
    end

    state.data.packs[pack_id] = nil
    state.save(true)
    bump_mutation()
    return true
end

-- Hide or unhide an official (or any) pack in native PackSelect & Studio
function M.set_pack_hidden(pack_id, hidden, opts)
    opts = opts or {}
    if not pack_id or pack_id == "" then return false, "pack_id 无效" end
    hidden = (hidden == true)
    if ark and ark.catalog and ark.catalog.set_pack_hidden then
        local ok, err = ark.catalog.set_pack_hidden(pack_id, hidden)
        if not ok then return false, err or "隐藏操作被拒绝" end
    end
    if hidden then
        state.data.hidden_official_packs[pack_id] = true
    else
        state.data.hidden_official_packs[pack_id] = nil
    end
    if not opts.defer_save then state.save(true) end
    if not opts.defer_refresh then bump_mutation() end
    return true
end

function M.is_pack_hidden(pack_id)
    if not pack_id or pack_id == "" then return false end
    if state.data.hidden_official_packs[pack_id] then return true end
    if ark and ark.catalog and ark.catalog.is_pack_hidden then
        local ok, v = pcall(ark.catalog.is_pack_hidden, pack_id)
        if ok and v then return true end
    end
    return false
end

function M.toggle_favorite(song_id)
    if not song_id or song_id == "" then return false end
    if state.data.favorites[song_id] then
        state.data.favorites[song_id] = nil
    else
        state.data.favorites[song_id] = true
    end
    state.save(false)
    bump_mutation()
    return state.data.favorites[song_id] == true
end

function M.set_pack_order(ordered_ids)
    if type(ordered_ids) ~= "table" then return false, "pack_ids 列表无效" end
    local clean = {}
    local seen = {}
    for _, pid in ipairs(ordered_ids) do
        local s = tostring(pid or "")
        if s ~= "" and not seen[s] and s:sub(1, 2) ~= "__" then
            seen[s] = true
            clean[#clean + 1] = s
        end
    end
    state.data.pack_order = clean
    if ark and ark.catalog and ark.catalog.set_pack_order then
        local ok, res, err = pcall(ark.catalog.set_pack_order, clean)
        if not ok then
            return false, tostring(res)
        end
        if res == false then
            return false, tostring(err or "同步原版曲包顺序失败")
        end
    end
    state.save(true)
    bump_mutation()
    return true
end

function M.undo_last()
    if not ark or not ark.catalog or not ark.catalog.undo_changes then
        return false, "当前运行时不支持撤销事务"
    end
    local res = ark.catalog.undo_changes()
    if not res or not res.ok then
        return false, (res and res.error) or "没有可撤销的历史变更"
    end
    bump_mutation()
    return true, res
end

-- Startup chunked restoration: pushes persisted packs, songs, and hidden pack state
-- onto state.runtime.frame_queue so launch never causes frame hitch or watchdog timeout.
local pending_restore

function M.enqueue_startup_restore(on_complete)
    if pending_restore then return end
    M.ensure_custom_category()
    M.apply_score_policy()

    local q = state.runtime.frame_queue
    local pack_list = {}
    for pid, prec in pairs(state.data.packs) do
        pack_list[#pack_list + 1] = { id = pid, rec = prec }
    end
    table.sort(pack_list, function(a, b) return a.id < b.id end)

    -- 1. Register persisted custom packs (2 per frame), self-healing any legacy non-native covers
    local plan = { songs = {}, pack_count = #pack_list, on_complete = on_complete }
    for i = 1, #pack_list, 2 do
        local chunk_end = math.min(#pack_list, i + 1)
        q:push(function()
            for j = i, chunk_end do
                local p = pack_list[j].rec
                if heal_legacy_non_native_pack_cover(p.id, p) then
                    plan.healed_pack = true
                end
                local safe_native = M.resolve_native_pack_cover(p)
                if p.native_cover_path == nil then p.native_cover_path = safe_native end
                pcall(ark.catalog.hot_register_pack, {
                    pack_id = p.id,
                    pack_json = p.pack_json,
                    cover_path = safe_native,
                    custom_category = p.custom_category or M.CUSTOM_CATEGORY_ID,
                    after_pack_id = p.after_pack_id or "base",
                    before_pack_id = p.before_pack_id or "",
                })
            end
        end, "restore_packs_" .. i)
    end

    -- Snapshot only records present at startup. A new import can complete while the
    -- game is still preparing its database and must not be submitted a second time.
    for sid, srec in pairs(state.data.songs) do
        plan.songs[#plan.songs + 1] = { id = sid, rec = srec }
    end
    table.sort(plan.songs, function(a, b) return a.id < b.id end)
    pending_restore = plan
    M.pump_startup_restore()
end

function M.pump_startup_restore()
    local plan = pending_restore
    if not plan then return end
    local song_list = plan.songs
    -- Wait outside FrameQueue. Queuing every batch against an empty native
    -- database would consume all request slots and starve unrelated work.
    if #song_list > 0 and ark.catalog and ark.catalog.live_status then
        local status = ark.catalog.live_status()
        if status and status.hooks_installed and not status.catalogue_ready then return end
    end
    pending_restore = nil

    -- 2. Register persisted custom songs in batches of 8 per frame via hot_register_songs
    local q = state.runtime.frame_queue
    local accepted = 0
    local BATCH = 8
    for i = 1, #song_list, BATCH do
        local chunk_end = math.min(#song_list, i + BATCH - 1)
        q:push(function()
            local batch = {}
            for j = i, chunk_end do
                local row = song_list[j]
                local srec = row.rec
                if state.data.songs[row.id] == srec then
                    if srec.store_item_id and srec.store_item_id ~= "" and ark.platform and ark.platform.store_get then
                        local ok, arec = pcall(ark.platform.store_get, state.MOD_ID, srec.store_item_id)
                        if ok and arec and arec.root_dir and arec.root_dir ~= "" then
                            srec.directory = arec.root_dir
                            srec.revision = arec.revision or srec.revision
                        end
                    end
                    batch[#batch + 1] = make_live_song_spec(srec)
                end
            end
            if #batch > 0 and ark.catalog.hot_register_songs then
                local rok, rres = pcall(ark.catalog.hot_register_songs, batch)
                if not rok and ark and ark.log then
                    ark.log("[ChartStudio] startup restore batch error: " .. tostring(rres))
                elseif type(rres) == "table" then
                    local fcnt = type(rres.failed) == "table" and #rres.failed or 0
                    local scnt = type(rres.registered or rres.succeeded) == "table" and #(rres.registered or rres.succeeded) or 0
                    accepted = accepted + scnt
                    if fcnt > 0 and ark.log then
                        ark.log("[ChartStudio] startup restore batch: succeeded=" .. tostring(scnt) .. " failed=" .. tostring(fcnt))
                    end
                end
            elseif #batch > 0 and ark.catalog.hot_register_song then
                for _, sp in ipairs(batch) do
                    local ok, registered = pcall(ark.catalog.hot_register_song, sp)
                    if ok and registered then accepted = accepted + 1 end
                end
            end
        end, "restore_songs_" .. i)
    end

    -- 3. Sync persisted hidden official packs & custom pack order to native PackList
    q:push(function()
        if ark and ark.catalog and ark.catalog.set_pack_hidden then
            for pid, is_hidden in pairs(state.data.hidden_official_packs) do
                if is_hidden then
                    pcall(ark.catalog.set_pack_hidden, pid, true)
                end
            end
        end
        if type(state.data.pack_order) == "table" and #state.data.pack_order > 0
            and ark and ark.catalog and ark.catalog.set_pack_order then
            pcall(ark.catalog.set_pack_order, state.data.pack_order)
        end
        if plan.healed_pack then
            state.save(true)
        end
        bump_mutation()
        if plan.on_complete then plan.on_complete(plan.pack_count, accepted, #song_list) end
    end, "restore_hidden_packs")
end

return M
