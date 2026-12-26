-- =============================================================================
-- importer/pipeline.lua — Chunked frame-budget import pipeline: ZIP extraction,
-- AFF full-difficulty SHA-256 duplicate/collision chain matching (id -> id_1 -> ...),
-- full-folder unknown file import (default ON), real-time BG conversion/staging,
-- batched hot_register_songs, managed incomplete asset persistence & work GC.
-- Strictly uses 3.2.0-beta loader APIs only (zero 3.2.1 host dependencies).
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local store = require("catalog.store")
local query = require("catalog.query")
local scanner = require("importer.scanner")
local repair = require("importer.songlist_repair")
local arcpkg_importer = require("importer.arcpkg_importer")

local M = {}

local job_seq = 0

local function collect_official_sets()
    local official_packs, official_songs, existing_custom_packs = {}, {}, {}
    local idx = query.ensure_index(utils.yield_checkpoint)
    utils.yield_checkpoint()
    for pid, p in pairs(idx.pack_by_id) do
        if p.is_custom then
            existing_custom_packs[pid] = true
        else
            official_packs[pid] = true
        end
    end
    for pid in pairs(state.data.packs or {}) do
        existing_custom_packs[pid] = true
    end
    for sid, s in pairs(idx.song_by_id) do
        if not s.is_custom then official_songs[sid] = true end
    end
    official_packs.base = true
    official_packs.single = true
    official_packs.favorite = true
    official_packs.arcaea = true
    return official_packs, official_songs, existing_custom_packs
end

local function list_visible_target_packs()
    local idx = query.ensure_index(utils.yield_checkpoint)
    utils.yield_checkpoint()
    local out = {}
    local seen = {}
    local function push_pack(id, name, is_custom, section, song_count)
        if not id or id == "" or seen[id] then return end
        seen[id] = true
        out[#out + 1] = {
            id = id,
            name = name or id,
            is_custom = is_custom == true,
            section = section or (is_custom and "custom" or "arcaea"),
            song_count = tonumber(song_count) or 0,
        }
    end
    local user_custom = {}
    for _, p in ipairs(idx.packs) do
        if not p.is_hidden and p.is_custom and p.id ~= store.DEFAULT_PACK_ID then
            user_custom[#user_custom + 1] = p
        end
    end
    for _, p in ipairs(user_custom) do
        push_pack(p.id, p.name, true, p.section, p.song_count)
    end
    local extra_custom = {}
    for pid, rec in pairs(state.data.packs or {}) do
        if pid ~= store.DEFAULT_PACK_ID and not seen[pid] then
            local pobj = type(rec.pack_json) == "string" and utils.json_decode(rec.pack_json) or nil
            local nm = (pobj and utils.pick_localized(pobj.name_localized, pid)) or pid
            local sec = (type(rec.studio_section) == "string" and rec.studio_section ~= "") and rec.studio_section or "custom"
            extra_custom[#extra_custom + 1] = { id = pid, name = nm, section = sec }
        end
    end
    table.sort(extra_custom, function(a, b) return a.name:lower() < b.name:lower() end)
    for _, p in ipairs(extra_custom) do
        push_pack(p.id, p.name, true, p.section, 0)
    end
    local def_p = idx.pack_by_id[store.DEFAULT_PACK_ID]
    push_pack(store.DEFAULT_PACK_ID, (def_p and def_p.name) or "星曜自制谱集 (Chart Studio)", true, "custom", def_p and def_p.song_count or 0)
    for _, p in ipairs(idx.packs) do
        if not p.is_hidden and not p.is_custom then
            push_pack(p.id, p.name, false, p.section, p.song_count)
        end
    end
    return out
end

local function make_work_dir(tag)
    job_seq = job_seq + 1
    local data_dir = ark and ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""
    local rel = string.format("studio_work/%s_%d_%d", tag or "job", utils.now_ms(), job_seq)
    if data_dir ~= "" then
        return utils.join_path(data_dir, rel), rel
    end
    local st = ark and ark.platform and ark.platform.status and ark.platform.status() or nil
    local root = (st and st.staging_root) or ""
    return utils.join_path(root, rel), nil
end

local function cleanup_storage_rel_dir(rel_dir)
    if type(rel_dir) ~= "string" or rel_dir == "" then return end
    if ark and ark.storage and ark.storage.clear_dir then
        pcall(ark.storage.clear_dir, rel_dir)
    end
end

local function release_stage_abs_dir(abs_dir)
    if type(abs_dir) ~= "string" or abs_dir == "" then return end
    if ark and ark.platform and ark.platform.release_import_stage then
        pcall(ark.platform.release_import_stage, abs_dir)
    end
end

-- Releases both legacy mod-files work dirs and arcpkg tmp_* staging_root dirs.
local function cleanup_import_opts_dirs(opts)
    if type(opts) ~= "table" then return end
    if opts.cleanup_work_rel then
        cleanup_storage_rel_dir(opts.cleanup_work_rel)
        opts.cleanup_work_rel = nil
    end
    if type(opts.arcpkg_stage_dirs) == "table" then
        for _, abs_dir in ipairs(opts.arcpkg_stage_dirs) do
            release_stage_abs_dir(abs_dir)
        end
        opts.arcpkg_stage_dirs = {}
    end
end

function M.cleanup_stale_work_dirs()
    if state.runtime.import_busy or state.runtime.pending_import_plan then return end
    if not (ark and ark.storage and ark.storage.list_files and ark.storage.clear_dir) then return end
    local ok, entries = pcall(ark.storage.list_files, "studio_work")
    if not ok or type(entries) ~= "table" then return end
    for _, e in ipairs(entries) do
        if type(e) == "table" and e.is_dir and type(e.path) == "string" and e.path ~= "" then
            local nm = utils.basename(e.path)
            if nm:sub(1, 6) == "unzip_" or nm:sub(1, 6) == "stage_" then
                pcall(ark.storage.clear_dir, "studio_work/" .. nm)
            end
        end
    end
end

-- =============================================================================
-- Full-Difficulty AFF SHA-256 Fingerprinting & Collision Chain Matcher
-- =============================================================================

local function resolve_asset_full_path(dir, rel)
    if type(rel) ~= "string" or rel == "" then return "" end
    if rel:find("/", 1, true) or rel:find(":", 1, true) then
        -- Absolute or already joined path vs relative subpath inside dir
        if rel:sub(1, 1) == "/" or rel:match("^[A-Za-z]:") then
            return rel
        end
    end
    return utils.join_path(dir or "", rel)
end

-- Compute SHA-256 map { ["0"] = hex, ... } for every present difficulty AFF file (0..4)
function M.compute_aff_hashes(dir, aff_files, reader)
    local hashes = {}
    local count = 0
    if type(aff_files) ~= "table" then return hashes, 0 end
    for rc = 0, 4 do
        local af = aff_files[rc] or aff_files[tostring(rc)]
        if type(af) == "string" and af ~= "" then
            local full = resolve_asset_full_path(dir, af)
            local h = nil
            if full ~= "" and ark and ark.platform and ark.platform.sha256_file then
                local ok, res = pcall(ark.platform.sha256_file, full)
                if ok and type(res) == "string" and res ~= "" then
                    h = res
                end
            end
            if not h and reader and reader.read_text then
                local txt = reader.read_text(dir or "", af)
                if type(txt) == "string" and txt ~= "" then
                    h = "fnv:" .. utils.hash_str(txt) .. ":" .. tostring(#txt)
                end
            elseif not h and ark and ark.platform and ark.platform.read_import_text and dir and dir ~= "" then
                local ok, txt = pcall(ark.platform.read_import_text, dir, af)
                if ok and type(txt) == "string" and txt ~= "" then
                    h = "fnv:" .. utils.hash_str(txt) .. ":" .. tostring(#txt)
                end
            end
            if h then
                hashes[tostring(rc)] = h
                count = count + 1
            end
        end
    end
    return hashes, count
end

-- Strict full-difficulty equality: BOTH must have >= 1 chart, and every difficulty 0..4 must match!
function M.aff_hashes_equal(h1, h2)
    if type(h1) ~= "table" or type(h2) ~= "table" then return false end
    local c1, c2 = 0, 0
    for rc = 0, 4 do
        local k = tostring(rc)
        local v1 = h1[k] or h1[rc]
        local v2 = h2[k] or h2[rc]
        local has1 = (type(v1) == "string" and v1 ~= "")
        local has2 = (type(v2) == "string" and v2 ~= "")
        if has1 ~= has2 then return false end
        if has1 then
            if v1 ~= v2 then return false end
            c1 = c1 + 1
            c2 = c2 + 1
        end
    end
    return c1 > 0 and c1 == c2
end

-- Lazily obtain (and backfill for legacy v1.3.x data!) existing song's full-difficulty AFF hashes
function M.get_existing_aff_hashes(song_id, rec)
    if type(rec) ~= "table" then return {}, 0 end
    if type(rec.aff_hashes) == "table" then
        local c = 0
        for rc = 0, 4 do
            local v = rec.aff_hashes[tostring(rc)] or rec.aff_hashes[rc]
            if type(v) == "string" and v ~= "" then c = c + 1 end
        end
        if c > 0 then return rec.aff_hashes, c end
    end
    local dir = rec.directory or ""
    if dir == "" and rec.store_item_id and rec.store_item_id ~= "" and ark and ark.platform and ark.platform.store_get then
        local ok, arec = pcall(ark.platform.store_get, state.MOD_ID, rec.store_item_id)
        if ok and arec and arec.root_dir and arec.root_dir ~= "" then
            dir = arec.root_dir
            rec.directory = dir
        end
    end
    if dir == "" then return {}, 0 end
    local aff_map = rec.aff_files
    if type(aff_map) ~= "table" or not next(aff_map) then
        -- Legacy single-chart record fallback
        aff_map = {}
        local fname = (type(rec.aff_filename) == "string" and rec.aff_filename ~= "")
            and rec.aff_filename or (tostring(rec.rating_class or 2) .. ".aff")
        aff_map[tostring(rec.rating_class or 2)] = fname
    end
    local hashes, count = M.compute_aff_hashes(dir, aff_map)
    if count > 0 then
        rec.aff_hashes = hashes
        state.save(false)
    end
    return hashes, count
end

local function extract_song_title_from_rec(rec, fallback)
    if type(rec) ~= "table" then return tostring(fallback or "") end
    local obj = type(rec.song_json) == "string" and utils.json_decode(rec.song_json) or nil
    if type(obj) == "table" and obj.title_localized then
        return utils.pick_localized(obj.title_localized, fallback or rec.id)
    end
    return tostring(fallback or rec.id or "")
end

-- Escape Lua pattern metacharacters in an ID prefix
local function escape_lua_pattern(s)
    return (tostring(s):gsub("([%(%)%.%%%+%-%*%?%[%]%^%$])", "%%%1"))
end

-- Analyze every ready song in `plan` against persisted `state.data.songs` AND earlier items in the same batch:
-- Walks the chain `id`, `id_1`, `id_2`, ... in ascending suffix order:
--   - All-difficulty AFF hashes match an existing song -> `same_chart_update` (offer overwrite of songlist & assets)
--   - All-difficulty AFF hashes match an earlier item in same batch -> `batch_duplicate` (default skip)
--   - ID exists in chain with different AFF hashes -> `id_collision` (never overwrite; assign smallest free `id_<N>`)
--   - Otherwise -> `new`
function M.analyze_plan_conflicts(plan, official_song_ids, opts)
    opts = opts or {}
    official_song_ids = official_song_ids or {}
    local existing_songs = state.data.songs or {}
    local batch_claimed = {} -- sid -> { hashes = ..., title = ... }

    local counts = {
        new = 0,
        same_chart_update = 0,
        id_collision = 0,
        batch_duplicate = 0,
        warnings = 0,
        bg_local = 0,
        bg_missing = 0,
        incomplete = #(plan.incomplete_songs or {}),
        deleted_skipped = tonumber(plan.deleted_skipped_count) or 0,
    }

    local function find_next_free_id(base_id)
        local k = 1
        while k <= 9999 do
            local cand = base_id .. "_" .. tostring(k)
            if not existing_songs[cand] and not batch_claimed[cand] and not official_song_ids[cand] then
                return cand
            end
            k = k + 1
        end
        return base_id .. "_" .. tostring(utils.now_ms() % 100000)
    end

    local function collect_chain_candidates(base_id)
        local chain = {}
        local seen = {}
        local pat = "^" .. escape_lua_pattern(base_id) .. "_(%d+)$"
        local function add_from(tbl)
            for sid in pairs(tbl) do
                if not seen[sid] then
                    if sid == base_id then
                        seen[sid] = true
                        chain[#chain + 1] = { id = sid, idx = 0 }
                    else
                        local nstr = sid:match(pat)
                        local n = nstr and tonumber(nstr)
                        if n and n >= 1 then
                            seen[sid] = true
                            chain[#chain + 1] = { id = sid, idx = n }
                        end
                    end
                end
            end
        end
        add_from(existing_songs)
        add_from(batch_claimed)
        table.sort(chain, function(a, b) return a.idx < b.idx end)
        return chain
    end

    for idx, ev in ipairs(plan.ready_songs or {}) do
        utils.yield_checkpoint()
        ev.plan_key = "r_" .. tostring(idx)
        ev.base_song_id = ev.song_id
        local assets = ev.assets or {}
        local hashes, hcount = M.compute_aff_hashes(assets.dir, assets.aff_files, opts.reader)
        ev.aff_hashes = hashes
        ev.aff_hash_count = hcount

        local base_id = ev.base_song_id
        local chain = collect_chain_candidates(base_id)
        local next_free = find_next_free_id(base_id)
        local matched = nil
        local checked_ids = {}

        for _, entry in ipairs(chain) do
            local cid = entry.id
            checked_ids[#checked_ids + 1] = cid
            if existing_songs[cid] then
                local eh = M.get_existing_aff_hashes(cid, existing_songs[cid])
                if M.aff_hashes_equal(hashes, eh) then
                    matched = { source = "existing", id = cid, rec = existing_songs[cid] }
                    break
                end
            elseif batch_claimed[cid] then
                if M.aff_hashes_equal(hashes, batch_claimed[cid].hashes) then
                    matched = { source = "batch", id = cid, info = batch_claimed[cid] }
                    break
                end
            end
        end

        if matched and matched.source == "existing" then
            ev.conflict_kind = "same_chart_update"
            ev.matched_existing_id = matched.id
            ev.matched_existing_title = extract_song_title_from_rec(matched.rec, matched.id)
            ev.matched_existing_pack = matched.rec.pack_id or ""
            ev.song_id = matched.id
            if ev.song_obj then ev.song_obj.id = matched.id end
            ev.suggested_new_id = next_free
            ev.chain_checked = checked_ids
            ev.default_action = "overwrite"
            counts.same_chart_update = counts.same_chart_update + 1
            batch_claimed[matched.id] = { hashes = hashes, title = ev.matched_existing_title }
        elseif matched and matched.source == "batch" then
            ev.conflict_kind = "batch_duplicate"
            ev.matched_existing_id = matched.id
            ev.matched_existing_title = matched.info.title or matched.id
            ev.suggested_new_id = next_free
            ev.chain_checked = checked_ids
            ev.default_action = "skip"
            counts.batch_duplicate = counts.batch_duplicate + 1
        elseif not existing_songs[base_id] and not batch_claimed[base_id] then
            ev.conflict_kind = "new"
            ev.default_action = "import"
            counts.new = counts.new + 1
            batch_claimed[base_id] = {
                hashes = hashes,
                title = utils.pick_localized(ev.song_obj and ev.song_obj.title_localized, base_id),
            }
        else
            ev.conflict_kind = "id_collision"
            ev.collided_ids = checked_ids
            ev.suggested_new_id = next_free
            ev.song_id = next_free
            if ev.song_obj then ev.song_obj.id = next_free end
            ev.default_action = "rename"
            counts.id_collision = counts.id_collision + 1
            batch_claimed[next_free] = {
                hashes = hashes,
                title = utils.pick_localized(ev.song_obj and ev.song_obj.title_localized, next_free),
            }
        end

        if type(ev.warnings) == "table" and #ev.warnings > 0 then
            counts.warnings = counts.warnings + 1
        end
        if ev.bg_status == "local_matched" then
            counts.bg_local = counts.bg_local + 1
        elseif ev.bg_status == "missing_fallback" then
            counts.bg_missing = counts.bg_missing + 1
        end
    end

    local inc_breakdown = { missing_aff = 0, missing_audio = 0, unmatched_shared = 0 }
    for idx, inc in ipairs(plan.incomplete_songs or {}) do
        inc.plan_key = "i_" .. tostring(idx)
        inc.conflict_kind = "incomplete"
        if inc.incomplete_reason == "unmatched_shared" then
            inc_breakdown.unmatched_shared = inc_breakdown.unmatched_shared + 1
        else
            for _, mr in ipairs(inc.missing_required or {}) do
                if tostring(mr):find("谱面", 1, true) then inc_breakdown.missing_aff = inc_breakdown.missing_aff + 1 end
                if tostring(mr):find("音频", 1, true) then inc_breakdown.missing_audio = inc_breakdown.missing_audio + 1 end
            end
        end
    end

    plan.conflict_counts = counts
    plan.incomplete_breakdown = inc_breakdown
    return plan
end

-- =============================================================================
-- The platform callback carries (ImageProcessResult, request_id). An accepted
-- write must finish before the source directory can be hashed or deleted.
-- =============================================================================

local function await_import(start)
    local done, value, reason
    local id, err = start(function(result, failure)
        done, value, reason = true, result, failure
    end)
    if not id or id == 0 then return nil, err end
    while not done do coroutine.yield() end
    return value, reason
end

local function copy_file(src, dst)
    if coroutine.isyieldable() and ark.platform.copy_import_file_async then
        return await_import(function(cb) return ark.platform.copy_import_file_async(src, dst, cb) end)
    end
    return ark.platform.copy_import_file(src, dst)
end

local function extract_archive(zip, dir)
    if coroutine.isyieldable() and ark.platform.extract_zip_secure_async then
        return await_import(function(cb) return ark.platform.extract_zip_secure_async(zip, dir, 32768, cb) end)
    end
    if state.detect_host_capabilities().zip_max_entries_opt then
        return ark.platform.extract_zip_secure(zip, dir, { max_entries = 32768 })
    end
    return ark.platform.extract_zip_secure(zip, dir)
end

local function await_image(start)
    if not coroutine.isyieldable() then return false end
    local result
    local ok, id = pcall(start, function(res)
        result = type(res) == "table" and res or { ok = false, error = "unconfirmed" }
    end)
    if not ok or not id or id == 0 then return false end
    while not result do coroutine.yield() end
    return result.ok, result.error
end

-- Stage an arcpkg-converted song directory VERBATIM (preserves songlist, .source/, Scenecontrol/,
-- .sc.json, videos, wav SFX, real audio/image extensions) and commit to the asset store.
local function stage_arcpkg_song(song_plan, stage_opts)
    stage_opts = stage_opts or {}
    local ap = song_plan.arcpkg or {}
    local src_dir = ap.source_dir or ""
    local sid = song_plan.song_id
    if src_dir == "" then return nil, "arcpkg 产物目录为空" end
    if not (ark.platform and ark.platform.import_entries) then
        return nil, "当前运行时缺少 import_entries"
    end

    local pst = (ark.platform and ark.platform.status and ark.platform.status()) or {}
    local stage_root = pst.staging_root or ""
    if stage_root == "" then return nil, "当前运行时缺少 staging_root" end

    job_seq = job_seq + 1
    local stage_dir = utils.join_path(stage_root, string.format("tmp_arcpkg_stage_%d_%d", utils.now_ms(), job_seq))
    local write_unconfirmed = false
    local copied_count = 0

    local function fail_and_clean(msg)
        if not write_unconfirmed then release_stage_abs_dir(stage_dir) end
        return nil, msg
    end

    local rel_list = {}
    local function collect(rel_prefix, depth)
        if depth > 12 or #rel_list >= 8192 then return end
        local dir_full = (rel_prefix == "") and src_dir or utils.join_path(src_dir, rel_prefix)
        local ok, entries = pcall(ark.platform.import_entries, dir_full)
        if not ok or type(entries) ~= "table" then return end
        for name, kind in pairs(entries) do
            if type(name) == "string" and name ~= "" and name ~= "__MACOSX" and name ~= ".DS_Store"
                and name:sub(1, 2) ~= "._" and name ~= ".src_pack_stage" then
                local rel = (rel_prefix == "") and name or (rel_prefix .. "/" .. name)
                if kind == "directory" then
                    collect(rel, depth + 1)
                elseif name ~= "arccreate-source.zip" then
                    rel_list[#rel_list + 1] = rel
                end
            end
        end
    end
    collect("", 0)

    for i, rel in ipairs(rel_list) do
        local dst_full = utils.join_path(stage_dir, rel)
        local okc, cerr = copy_file(utils.join_path(src_dir, rel), dst_full)
        if cerr == "unconfirmed" then write_unconfirmed = true end
        if not okc then
            return fail_and_clean("复制 arcpkg 资源失败 (" .. rel .. "): " .. tostring(cerr))
        end
        copied_count = copied_count + 1
        if i % 64 == 0 then utils.yield_checkpoint() end
    end
    if write_unconfirmed then return fail_and_clean("文件写入结果未确认，已停止导入") end
    if copied_count == 0 then
        return fail_and_clean("arcpkg 产物目录中没有文件")
    end

    local obj = utils.deep_copy(song_plan.song_obj or {})
    obj.id = sid
    obj.set = song_plan.pack_id
    local sl_text = utils.json_encode(obj)
    if not sl_text or not (ark.storage and ark.storage.write_file and ark.storage.delete_file) then
        return fail_and_clean("无法生成 songlist 文件")
    end
    -- Write a single tiny temp JSON inside mod files, copy into stage_dir in staging_root, then delete it
    -- immediately so we never blow the 1024-file private mod storage budget with arcpkg assets.
    local tmp_rel = "studio_work/_arcpkg_sl_" .. tostring(job_seq) .. ".json"
    local data_dir = (ark.storage and ark.storage.data_dir and ark.storage.data_dir()) or ""
    local tmp_abs = utils.join_path(data_dir, tmp_rel)
    local wok, werr = ark.storage.write_file(tmp_rel, sl_text)
    if not wok then
        return fail_and_clean("写入 songlist 失败: " .. tostring(werr))
    end
    local sc_ok, sc_err = copy_file(tmp_abs, utils.join_path(stage_dir, "songlist"))
    pcall(ark.storage.delete_file, tmp_rel)
    if not sc_ok then
        return fail_and_clean("复制 songlist 失败: " .. tostring(sc_err))
    end

    local staged_affs, audio_map, jacket_map, bg_map = {}, {}, {}, {}
    local base_audio, first_audio, base_jacket, first_jacket = nil, nil, nil, nil
    local mask = 0
    local first_rc = nil
    local aff_n = 0
    for _, d in ipairs(ap.difficulties or {}) do
        local rc = tonumber(d.rating_class)
        if rc and rc >= 0 and rc <= 4 then
            rc = math.floor(rc)
            local aff_name = (type(d.aff_file) == "string" and d.aff_file ~= "")
                and d.aff_file or (tostring(rc) .. ".aff")
            staged_affs[rc] = aff_name
            aff_n = aff_n + 1
            mask = mask | (1 << rc)
            first_rc = first_rc or rc
            if type(d.audio_file) == "string" and d.audio_file ~= "" then
                first_audio = first_audio or d.audio_file
                if d.audio_override then
                    audio_map[rc] = d.audio_file
                else
                    base_audio = base_audio or d.audio_file
                end
            end
            if type(d.jacket_file) == "string" and d.jacket_file ~= "" then
                first_jacket = first_jacket or d.jacket_file
                if d.jacket_override then
                    jacket_map[rc] = d.jacket_file
                else
                    base_jacket = base_jacket or d.jacket_file
                end
            end
            if type(d.background_file) == "string" and d.background_file ~= "" then
                bg_map[rc] = d.background_file
            end
        end
    end
    base_audio = base_audio or first_audio
    base_jacket = base_jacket or first_jacket
    local rating_class = (staged_affs[2] and 2) or (staged_affs[3] and 3) or (staged_affs[4] and 4)
        or first_rc or 2

    local existing = state.data.songs[sid]
    local store_item_id = (existing and existing.store_item_id and existing.store_item_id ~= "")
        and existing.store_item_id or ("song_" .. sid)
    local rec, cerr
    if ark.platform.store_commit_async and coroutine.isyieldable() then
        rec, cerr = await_import(function(cb)
            return ark.platform.store_commit_async(state.MOD_ID, store_item_id, stage_dir, cb)
        end)
    else
        rec, cerr = ark.platform.store_commit(state.MOD_ID, store_item_id, stage_dir)
    end
    if cerr ~= "unconfirmed" then release_stage_abs_dir(stage_dir) end
    if not rec then
        return nil, "提交资产库失败: " .. tostring(cerr)
    end
    if ark.platform.store_gc then pcall(ark.platform.store_gc, state.MOD_ID, store_item_id) end

    local aff_hashes = song_plan.aff_hashes
    if type(aff_hashes) ~= "table" or not next(aff_hashes) then
        aff_hashes = M.compute_aff_hashes(rec.root_dir, staged_affs)
    end

    return {
        id = sid,
        pack_id = song_plan.pack_id,
        allow_existing_official_pack = (song_plan.allow_existing_official_pack == true),
        song_obj = obj,
        store_item_id = store_item_id,
        directory = rec.root_dir,
        revision = rec.revision,
        aff_files = staged_affs,
        aff_hashes = aff_hashes,
        audio_filename = base_audio or "",
        audio_files = next(audio_map) and audio_map or nil,
        jacket_filename = base_jacket or "",
        jacket_files = next(jacket_map) and jacket_map or nil,
        background_filename = "",
        background_files = next(bg_map) and bg_map or nil,
        bg_status = "native_ok",
        extra_file_count = math.max(0, copied_count - aff_n),
        imported_unknown_files = true,
        is_arcpkg = true,
        rating_class = rating_class,
        declared_class_mask = mask,
        keep_local_scores = (state.settings.score_policy == "local_only"),
    }
end

-- Stage a single song plan into a clean canonical directory and commit to SHA-256 Asset Store
local function stage_and_commit_song(song_plan, stage_opts)
    stage_opts = stage_opts or {}
    if song_plan.arcpkg then
        return stage_arcpkg_song(song_plan, stage_opts)
    end
    local import_unknown = (stage_opts.import_unknown_files ~= nil)
        and (stage_opts.import_unknown_files == true)
        or (state.settings.import_unknown_files ~= false)

    local assets = song_plan.assets or {}
    local src_dir = assets.dir or ""
    local sid = song_plan.song_id
    local stage_dir, stage_rel = make_work_dir("stage_" .. sid)

    local copied_any = false
    local write_unconfirmed = false
    local written_rel = {} -- lowercase rel path -> true

    local function copy_rel(src_name, dst_name)
        if not src_name or src_name == "" then return nil end
        local src_full = resolve_asset_full_path(src_dir, src_name)
        local dst_full = utils.join_path(stage_dir, dst_name)
        if write_unconfirmed then return nil, "unconfirmed" end
        local ok, err = copy_file(src_full, dst_full)
        if err == "unconfirmed" then write_unconfirmed = true end
        if not ok then return nil, err end
        copied_any = true
        written_rel[utils.lower_ascii(utils.norm_path(dst_name))] = true
        return dst_name
    end

    local function copy_image_rel(src_name, dst_stem)
        if write_unconfirmed or not src_name or src_name == "" then return nil end
        local ext = utils.ext_lower(src_name)
        local src_full = resolve_asset_full_path(src_dir, src_name)
        if ext == "webp" then
            local dst_name = dst_stem .. ".png"
            local dst_full = utils.join_path(stage_dir, dst_name)
            local tok, err = await_image(function(cb)
                return ark.platform.process_image(src_full, dst_full, {
                    width = 0, height = 0, fit = "contain", format = "png", quality = 95,
                }, cb)
            end)
            if tok then
                copied_any = true
                written_rel[utils.lower_ascii(utils.norm_path(dst_name))] = true
                return dst_name
            end
            if err == "timeout" or err == "unconfirmed" then
                write_unconfirmed = true
                return nil
            end
            return copy_rel(src_name, dst_stem .. ".webp")
        end
        local out_ext = (ext == "png") and "png" or "jpg"
        -- Best-effort media header sanity check on non-webp images (log warning only, never false-reject)
        if src_dir ~= "" and not src_name:find("/", 1, true) and not src_name:find(":", 1, true)
            and ark.platform.validate_import_media then
            local vok, verr = pcall(ark.platform.validate_import_media, src_dir, src_name, "image")
            if vok and verr == nil and ark and ark.log then
                ark.log("[ChartStudio] Image header warning for " .. sid .. "/" .. src_name)
            end
        end
        return copy_rel(src_name, dst_stem .. "." .. out_ext)
    end

    local function fail_and_clean(msg)
        if not write_unconfirmed then cleanup_storage_rel_dir(stage_rel) end
        return nil, msg
    end

    -- 1. Copy AFF charts
    local staged_affs = {}
    for rc = 0, 4 do
        local af = assets.aff_files and (assets.aff_files[rc] or assets.aff_files[tostring(rc)])
        if af and af ~= "" then
            local dst, err = copy_rel(af, tostring(rc) .. ".aff")
            if not dst then return fail_and_clean("复制谱面失败 (" .. af .. "): " .. tostring(err)) end
            staged_affs[rc] = dst
        end
    end

    -- 2. Copy base audio, preview audio, & difficulty audio overrides
    local staged_audio = nil
    if assets.audio_file and assets.audio_file ~= "" then
        local dst, err = copy_rel(assets.audio_file, "base.ogg")
        if not dst then return fail_and_clean("复制音频失败: " .. tostring(err)) end
        staged_audio = dst
    end
    local staged_preview = nil
    if assets.preview_audio and assets.preview_audio ~= "" then
        staged_preview = copy_rel(assets.preview_audio, "preview.ogg")
    end
    local staged_audio_map = {}
    if type(assets.audio_files) == "table" then
        for rc, fname in pairs(assets.audio_files) do
            local rcn = tonumber(rc)
            if rcn then
                local dst = copy_rel(fname, tostring(math.floor(rcn)) .. ".ogg")
                if dst then staged_audio_map[math.floor(rcn)] = dst end
            end
        end
    end
    -- 2b. Copy custom ArcTap / song SFX audio files (.wav & extra .ogg) + specialscene metadata
    if type(assets.sfx_files) == "table" and #assets.sfx_files > 0 then
        local reserved_audio = {
            ["base.ogg"] = true, ["preview.ogg"] = true,
            ["0.ogg"] = true, ["1.ogg"] = true, ["2.ogg"] = true, ["3.ogg"] = true, ["4.ogg"] = true,
        }
        local copied_sfx = {}
        for _, fname in ipairs(assets.sfx_files) do
            if type(fname) == "string" and fname ~= "" then
                local base_name = utils.basename(fname)
                local low_name = utils.lower_ascii(base_name)
                if base_name ~= "" and not reserved_audio[low_name] then
                    if not copied_sfx[base_name] then
                        copy_rel(fname, base_name)
                        copied_sfx[base_name] = true
                    end
                    if low_name ~= base_name and not copied_sfx[low_name] then
                        copy_rel(fname, low_name)
                        copied_sfx[low_name] = true
                    end
                end
            end
        end
    end
    if type(assets.specialscene_file) == "string" and assets.specialscene_file ~= "" then
        copy_rel(assets.specialscene_file, utils.basename(assets.specialscene_file))
    end

    -- 3. Copy jacket & small jacket (or render placeholder if missing)
    local staged_jacket = nil
    if assets.jacket_file and assets.jacket_file ~= "" then
        staged_jacket = copy_image_rel(assets.jacket_file, "base")
    end
    if not staged_jacket and not write_unconfirmed and ark.platform and ark.platform.render_placeholder_cover then
        local ph_path = utils.join_path(stage_dir, "base.png")
        local title = utils.pick_localized(song_plan.song_obj and song_plan.song_obj.title_localized, sid)
        local artist = (song_plan.song_obj and song_plan.song_obj.artist) or ""
        local spec = {
            title = title,
            subtitle = artist,
            width = 512,
            height = 512,
            bg_top_color = "#1E2548",
            bg_bottom_color = "#12152C",
            accent_color = "#6CE4FF",
            style = "jacket_square",
        }
        local rendered, err = await_image(function(cb)
            return ark.platform.render_placeholder_cover(ph_path, spec, cb)
        end)
        if rendered then
            staged_jacket = "base.png"
            written_rel["base.png"] = true
        elseif err == "timeout" or err == "unconfirmed" then
            write_unconfirmed = true
        end
    end

    local staged_small = nil
    if assets.small_jacket_file and assets.small_jacket_file ~= "" then
        staged_small = copy_image_rel(assets.small_jacket_file, "base_256")
    end

    local staged_jacket_map = {}
    if type(assets.jacket_files) == "table" then
        for rc, fname in pairs(assets.jacket_files) do
            local rcn = tonumber(rc)
            if rcn then
                local dst = copy_image_rel(fname, tostring(math.floor(rcn)))
                if dst then staged_jacket_map[math.floor(rcn)] = dst end
            end
        end
    end

    -- 4. Copy custom background(s) if included (preserves PNG/JPG & converts WebP)
    local staged_bg = nil
    if assets.bg_file and assets.bg_file ~= "" then
        staged_bg = copy_image_rel(assets.bg_file, "bg")
    end
    local staged_bg_map = {}
    if type(assets.bg_files) == "table" then
        for rc, fname in pairs(assets.bg_files) do
            local rcn = tonumber(rc)
            if rcn then
                local dst = copy_image_rel(fname, "bg_" .. tostring(math.floor(rcn)))
                if dst then staged_bg_map[math.floor(rcn)] = dst end
            end
        end
    end

    -- Leave an uncertain write in its unique staging directory for stale-work cleanup.
    if write_unconfirmed then return nil, "文件写入结果未确认，已停止导入" end

    -- 5. Full-folder unknown/extra file import (default ON): preserve all other files & asset subdirs
    --    (e.g. extra SFX, videos, scripts, storyboard layers, textures) so nothing is ever lost!
    local copied_extra_count = 0
    if import_unknown and type(assets.all_rel_files) == "table" and src_dir ~= "" then
        for _, rel in ipairs(assets.all_rel_files) do
            if type(rel) == "string" and rel ~= "" then
                local norm_rel = utils.norm_path(rel)
                local low_rel = utils.lower_ascii(norm_rel)
                -- Never overwrite canonical staged slots or import traversal paths
                if norm_rel:sub(1, 1) ~= "/" and not norm_rel:find("..", 1, true) and not written_rel[low_rel] then
                    local ok_extra, err_extra = copy_rel(norm_rel, norm_rel)
                    if ok_extra then
                        copied_extra_count = copied_extra_count + 1
                    elseif ark and ark.log then
                        ark.log("[ChartStudio] Skipped unknown file '" .. norm_rel .. "' in " .. sid .. ": " .. tostring(err_extra))
                    end
                end
            end
        end
    end

    if write_unconfirmed then return nil, "文件写入结果未确认，已停止导入" end
    if not copied_any then
        return fail_and_clean("未发现可复制的谱面或音频文件")
    end

    -- 6. Commit staged directory to immutable SHA-256 revisioned asset store
    local existing = state.data.songs[sid]
    local store_item_id = (existing and existing.store_item_id and existing.store_item_id ~= "")
        and existing.store_item_id or ("song_" .. sid)
    local rec, cerr
    if ark.platform.store_commit_async and coroutine.isyieldable() then
        rec, cerr = await_import(function(cb)
            return ark.platform.store_commit_async(state.MOD_ID, store_item_id, stage_dir, cb)
        end)
    else
        rec, cerr = ark.platform.store_commit(state.MOD_ID, store_item_id, stage_dir)
    end
    if cerr ~= "unconfirmed" then cleanup_storage_rel_dir(stage_rel) end
    if not rec then
        return nil, "提交资产库失败: " .. tostring(cerr)
    end
    if ark.platform.store_gc then
        pcall(ark.platform.store_gc, state.MOD_ID, store_item_id)
    end

    -- Compute/confirm persisted full-difficulty AFF hashes from the committed asset store
    local aff_hashes = song_plan.aff_hashes
    if type(aff_hashes) ~= "table" or not next(aff_hashes) then
        aff_hashes = M.compute_aff_hashes(rec.root_dir, staged_affs)
    end

    return {
        id = sid,
        pack_id = song_plan.pack_id,
        allow_existing_official_pack = (song_plan.allow_existing_official_pack == true),
        song_obj = song_plan.song_obj,
        store_item_id = store_item_id,
        directory = rec.root_dir,
        revision = rec.revision,
        aff_files = staged_affs,
        aff_hashes = aff_hashes,
        audio_filename = staged_audio or "",
        preview_audio_filename = staged_preview or "",
        audio_files = next(staged_audio_map) and staged_audio_map or nil,
        jacket_filename = staged_jacket or "",
        small_jacket_filename = staged_small or "",
        jacket_files = next(staged_jacket_map) and staged_jacket_map or nil,
        background_filename = staged_bg or "",
        background_files = next(staged_bg_map) and staged_bg_map or nil,
        bg_status = song_plan.bg_status or "native_ok",
        extra_file_count = copied_extra_count,
        imported_unknown_files = import_unknown,
        rating_class = song_plan.rating_class or 2,
        declared_class_mask = song_plan.declared_class_mask or 0,
        keep_local_scores = (state.settings.score_policy == "local_only"),
    }
end

-- Persist any existing assets of an incomplete song into a managed mod-data folder BEFORE
-- release_import_stage / unzip cleanup deletes the picker staging directory!
local function persist_incomplete_assets(inc)
    local assets = utils.deep_copy(inc.assets or { aff_files = {} })
    local src_dir = assets.dir or ""
    if src_dir == "" or not (ark and ark.platform and ark.platform.copy_import_file) then
        return assets, nil
    end
    local data_dir = ark and ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""
    if data_dir == "" then return assets, nil end

    job_seq = job_seq + 1
    local draft_tag = string.format("draft_%s_%d_%d", utils.sanitize_id(inc.song_id or "inc", "inc"), utils.now_ms(), job_seq)
    local managed_rel = "studio_incomplete/" .. draft_tag
    local managed_dir = utils.join_path(data_dir, managed_rel)
    local copied = {}
    local any_copied = false

    local function copy_into_managed(rel)
        if type(rel) ~= "string" or rel == "" then return rel end
        local norm = utils.norm_path(rel)
        if copied[norm] then return copied[norm] end
        local src_full = resolve_asset_full_path(src_dir, rel)
        local dst_rel = (norm:sub(1, 1) == "/" or norm:match("^[A-Za-z]:") or norm:find("..", 1, true))
            and utils.basename(norm) or norm
        local dst_full = utils.join_path(managed_dir, dst_rel)
        local ok = copy_file(src_full, dst_full)
        if ok then
            any_copied = true
            copied[norm] = dst_rel
            return dst_rel
        end
        return rel
    end

    local function normalize_rc_table(tbl)
        if type(tbl) ~= "table" then return nil end
        local out = {}
        for rc, val in pairs(tbl) do
            if type(val) == "string" and val ~= "" then
                out[tostring(rc)] = copy_into_managed(val)
            end
        end
        return out
    end

    if type(assets.aff_files) == "table" then
        assets.aff_files = normalize_rc_table(assets.aff_files)
    end
    if assets.audio_file then assets.audio_file = copy_into_managed(assets.audio_file) end
    if assets.preview_audio then assets.preview_audio = copy_into_managed(assets.preview_audio) end
    if type(assets.audio_files) == "table" then
        assets.audio_files = normalize_rc_table(assets.audio_files)
    end
    if assets.jacket_file then assets.jacket_file = copy_into_managed(assets.jacket_file) end
    if assets.small_jacket_file then assets.small_jacket_file = copy_into_managed(assets.small_jacket_file) end
    if type(assets.jacket_files) == "table" then
        assets.jacket_files = normalize_rc_table(assets.jacket_files)
    end
    if assets.bg_file then assets.bg_file = copy_into_managed(assets.bg_file) end
    if type(assets.bg_files) == "table" then
        assets.bg_files = normalize_rc_table(assets.bg_files)
    end
    if type(assets.sfx_files) == "table" then
        for i, f in ipairs(assets.sfx_files) do assets.sfx_files[i] = copy_into_managed(f) end
    end
    if assets.specialscene_file then assets.specialscene_file = copy_into_managed(assets.specialscene_file) end
    if type(assets.all_rel_files) == "table" then
        for i, f in ipairs(assets.all_rel_files) do assets.all_rel_files[i] = copy_into_managed(f) end
    end

    if any_copied then
        assets.dir = managed_dir
        return assets, managed_rel
    end
    return assets, nil
end

-- Execute a prebuilt import plan cooperatively across frames
function M.execute_plan(plan, opts, on_complete)
    opts = opts or {}
    local q = state.runtime.frame_queue
    state.runtime.import_busy = true
    state.runtime.import_progress = 0
    state.runtime.import_status = "正在准备导入..."

    local summary = {
        packs_imported = 0,
        songs_imported = 0,
        songs_updated = 0,
        songs_renamed = 0,
        songs_skipped = 0,
        songs_incomplete = 0,
        songs_incomplete_skipped = 0,
        failed = {},
        renamed_pairs = {},
        updated_ids = {},
        notes = utils.shallow_copy(plan.notes or {}),
    }

    local ready_to_run = {}
    for _, sp in ipairs(plan.ready_songs or {}) do
        local action = sp.resolved_action or sp.default_action or "import"
        if action == "skip" then
            summary.songs_skipped = summary.songs_skipped + 1
        else
            ready_to_run[#ready_to_run + 1] = sp
        end
    end

    local total_steps = math.max(1, #plan.packs + #ready_to_run + 2)
    local done_steps = 0
    local staged_batch = {}

    -- Step 1: Register packs (deferred save/refresh until batch completes!)
    for _, pack_plan in ipairs(plan.packs) do
        q:push(function()
            done_steps = done_steps + 1
            state.runtime.import_progress = math.floor((done_steps / total_steps) * 100)
            state.runtime.import_status = "导入曲包: " .. pack_plan.id
            local ok, err = store.upsert_pack({
                id = pack_plan.id,
                pack_obj = pack_plan.pack_obj,
                custom_category = store.CUSTOM_CATEGORY_ID,
                after_pack_id = "base",
            }, { defer_save = true, defer_refresh = true })
            if ok then
                summary.packs_imported = summary.packs_imported + 1
                if pack_plan.cover_src and pack_plan.cover_src ~= "" then
                    store.patch_pack_cover(pack_plan.id, pack_plan.cover_src)
                end
            else
                summary.failed[#summary.failed + 1] = pack_plan.id .. ": " .. tostring(err)
            end
        end, "import_pack_" .. pack_plan.id)
    end

    -- Step 2: Stage + commit each ready song to asset store (1 per frame; register in batch at finalize!)
    for _, song_plan in ipairs(ready_to_run) do
        q:push(function()
            done_steps = done_steps + 1
            state.runtime.import_progress = math.floor((done_steps / total_steps) * 100)
            local action = song_plan.resolved_action or song_plan.default_action or "import"
            state.runtime.import_status = (action == "overwrite" and "覆盖更新: " or "准备曲目: ") .. song_plan.song_id
            local staged_rec, serr = stage_and_commit_song(song_plan, {
                import_unknown_files = opts.import_unknown_files,
            })
            if not staged_rec then
                summary.failed[#summary.failed + 1] = song_plan.song_id .. ": " .. tostring(serr)
                return
            end
            staged_batch[#staged_batch + 1] = {
                rec = staged_rec,
                is_update = (action == "overwrite"),
                was_renamed = (action == "rename" and song_plan.base_song_id and song_plan.base_song_id ~= song_plan.song_id),
                base_song_id = song_plan.base_song_id,
            }
        end, "stage_song_" .. song_plan.song_id)
    end

    -- Step 3: Batch-register all staged songs via hot_register_songs (1 index swap per 128 songs!),
    --         persist kept incomplete assets BEFORE releasing stage/unzip dirs, and save ONCE!
    q:push(function()
        done_steps = done_steps + 1
        state.runtime.import_progress = math.floor((done_steps / total_steps) * 100)
        state.runtime.import_status = "正在批量注册曲库索引..."

        if #staged_batch > 0 then
            local bres = store.upsert_songs_batch(staged_batch, { defer_save = true, defer_refresh = true })
            local meta_by_id = {}
            for _, item in ipairs(staged_batch) do
                meta_by_id[item.rec.id] = item
            end
            for _, s in ipairs(bres.succeeded or {}) do
                local m = meta_by_id[s.id]
                summary.songs_imported = summary.songs_imported + 1
                if s.is_update then
                    summary.songs_updated = summary.songs_updated + 1
                    summary.updated_ids[#summary.updated_ids + 1] = s.id
                elseif m and m.was_renamed then
                    summary.songs_renamed = summary.songs_renamed + 1
                    summary.renamed_pairs[#summary.renamed_pairs + 1] = {
                        from = m.base_song_id,
                        to = s.id,
                    }
                end
            end
            for _, f in ipairs(bres.failed or {}) do
                summary.failed[#summary.failed + 1] = tostring(f.id) .. ": " .. tostring(f.error)
            end
        end

        -- Enqueue incomplete songs (copying any present assets into managed storage before stage release!)
        local skip_inc = (opts.incomplete_policy == "skip")
        for _, inc in ipairs(plan.incomplete_songs or {}) do
            if skip_inc or inc.resolved_action == "skip" then
                summary.songs_incomplete_skipped = summary.songs_incomplete_skipped + 1
            else
                summary.songs_incomplete = summary.songs_incomplete + 1
                local persisted_assets, managed_rel = persist_incomplete_assets(inc)
                state.data.incomplete_queue[#state.data.incomplete_queue + 1] = {
                    id = inc.song_id,
                    pack_id = inc.pack_id,
                    song_obj = inc.song_obj,
                    assets = persisted_assets,
                    managed_rel_dir = managed_rel,
                    incomplete_reason = inc.incomplete_reason or "missing_media",
                    missing_required = inc.missing_required,
                    repair_notes = inc.repair_notes,
                    created_at = utils.now_ms(),
                }
            end
        end

        state.save(true)
        store.bump_mutation()
        query.invalidate()
        state.runtime.import_busy = false
        state.runtime.import_progress = 100
        state.runtime.import_status = ""

        if opts.release_stage and ark.platform and ark.platform.release_import_stage then
            pcall(ark.platform.release_import_stage, opts.release_stage)
        end
        cleanup_import_opts_dirs(opts)

        if #(plan.nested_archives or {}) > 0 and not opts.no_recurse_zip then
            for _, zpath in ipairs(plan.nested_archives) do
                M.import_zip(zpath, { no_recurse_zip = true })
            end
        end

        local parts = {}
        if summary.packs_imported > 0 then parts[#parts + 1] = summary.packs_imported .. " 曲包" end
        local new_cnt = math.max(0, summary.songs_imported - summary.songs_updated - summary.songs_renamed)
        if new_cnt > 0 then parts[#parts + 1] = new_cnt .. " 新增" end
        if summary.songs_updated > 0 then parts[#parts + 1] = summary.songs_updated .. " 覆盖更新" end
        if summary.songs_renamed > 0 then parts[#parts + 1] = summary.songs_renamed .. " 碰撞重命名" end
        if summary.songs_skipped > 0 then parts[#parts + 1] = summary.songs_skipped .. " 已跳过" end
        if summary.songs_incomplete > 0 then parts[#parts + 1] = summary.songs_incomplete .. " 待补全" end
        if #summary.failed > 0 then parts[#parts + 1] = #summary.failed .. " 失败" end
        local msg = "导入完成：" .. (#parts > 0 and table.concat(parts, "，") or "无变更")
        if ark and ark.storage and ark.storage.write_file then
            pcall(ark.storage.write_file, "studio_last_import_summary.json", utils.json_encode(summary) or "{}")
        end
        if #summary.failed > 0 and ark and ark.log then
            for _, f in ipairs(summary.failed) do
                pcall(ark.log, "warn", "[ChartStudio] Import item failed: " .. tostring(f))
            end
        end
        state.notify(msg, 3.8)
        if on_complete then on_complete(summary) end
    end, "import_finalize")
end

-- =============================================================================
-- Interactive Preview Payload (Summary + Paginated/Filtered Song View)
-- =============================================================================

local DIFF_NAMES = { [0] = "PST", [1] = "PRS", [2] = "FTR", [3] = "BYD", [4] = "ETR" }

local function summarize_song_item(ev)
    local obj = ev.song_obj or {}
    local diffs = {}
    for _, d in ipairs(obj.difficulties or {}) do
        local rc = tonumber(d.ratingClass or d.rating_class) or 2
        local r = tonumber(d.rating)
        if r == nil or r >= 0 then
            local rp = (d.ratingPlus == true or d.rating_plus == true)
            local alias = tonumber(d.ratingClassAlias or d.rating_class_alias) or 0
            local custom_label = (type(d.ark_difficulty_label) == "string" and d.ark_difficulty_label ~= "")
                and d.ark_difficulty_label or nil
            local dname = custom_label or ((rc == 3 and alias == 1) and "INS" or (DIFF_NAMES[rc] or tostring(rc)))
            diffs[#diffs + 1] = {
                rc = rc,
                alias = (alias ~= 0) and alias or nil,
                name = dname,
                label = utils.format_rating(r or 0, rp),
                diff_label = custom_label,
                diff_color = (type(d.ark_difficulty_color) == "string") and d.ark_difficulty_color or nil,
                diff_side = tonumber(d.ark_diff_side),
            }
        end
    end
    local a = ev.assets or {}
    return {
        plan_key = ev.plan_key or ev.song_id,
        song_id = ev.song_id,
        base_song_id = ev.base_song_id or ev.song_id,
        title = utils.pick_localized(obj.title_localized, ev.song_id),
        artist = tostring(obj.artist or "Unknown Artist"),
        bpm = tostring(obj.bpm or "?"),
        side = tonumber(obj.side) or 0,
        diffs = diffs,
        raw_set = tostring(ev.raw_set or ""),
        target_pack_id = tostring(ev.pack_id or store.DEFAULT_PACK_ID),
        set_status = tostring(ev.set_status or "existing"),
        conflict_kind = tostring(ev.conflict_kind or "new"),
        default_action = tostring(ev.default_action or "import"),
        matched_existing_id = ev.matched_existing_id,
        matched_existing_title = ev.matched_existing_title,
        matched_existing_pack = ev.matched_existing_pack,
        suggested_new_id = ev.suggested_new_id,
        collided_ids = ev.collided_ids,
        bg_id = tostring(ev.bg_id or obj.bg or ""),
        bg_status = tostring(ev.bg_status or "native_ok"),
        bg_source = tostring(ev.bg_source or ""),
        has_local_bg = (type(a.bg_file) == "string" and a.bg_file ~= ""),
        extra_file_count = tonumber(ev.extra_file_count) or #(a.unknown_files or {}),
        incomplete_reason = ev.incomplete_reason,
        repair_notes = ev.repair_notes or {},
        warnings = ev.warnings or {},
        missing_required = ev.missing_required or {},
        has_jacket = (type(a.jacket_file) == "string" and a.jacket_file ~= ""),
        has_audio = (type(a.audio_file) == "string" and a.audio_file ~= ""),
        has_preview = (type(a.preview_audio) == "string" and a.preview_audio ~= ""),
    }
end

local function matches_preview_filter(ev, filter)
    if not filter or filter == "" or filter == "all" then return true end
    if filter == "new" then return ev.conflict_kind == "new" end
    if filter == "update" then return ev.conflict_kind == "same_chart_update" end
    if filter == "collision" then return ev.conflict_kind == "id_collision" or ev.conflict_kind == "batch_duplicate" end
    if filter == "warn" then
        return (type(ev.warnings) == "table" and #ev.warnings > 0)
            or ev.bg_status == "local_matched"
            or ev.bg_status == "missing_fallback"
    end
    if filter == "incomplete" then return ev.conflict_kind == "incomplete" end
    return true
end

-- Paginated query over the active pending import plan (prevents 8 MiB IPC overflow on 600+ song bundles!)
function M.get_preview_page(plan_id, filter, page, page_size)
    local pending = state.runtime.pending_import_plan
    if not pending or (plan_id and plan_id ~= "" and pending.id ~= plan_id) then
        return nil, "待确认的导入任务已过期"
    end
    local plan = pending.plan
    filter = tostring(filter or "all")
    page_size = utils.clamp(math.floor(tonumber(page_size) or 30), 10, 100)
    page = math.max(1, math.floor(tonumber(page) or 1))

    local pool = {}
    if filter == "incomplete" then
        for _, s in ipairs(plan.incomplete_songs or {}) do pool[#pool + 1] = s end
    elseif filter == "all" then
        for _, s in ipairs(plan.ready_songs or {}) do pool[#pool + 1] = s end
        for _, s in ipairs(plan.incomplete_songs or {}) do pool[#pool + 1] = s end
    else
        for _, s in ipairs(plan.ready_songs or {}) do
            if matches_preview_filter(s, filter) then pool[#pool + 1] = s end
        end
    end

    local total = #pool
    local total_pages = math.max(1, math.ceil(total / page_size))
    if page > total_pages then page = total_pages end
    local start_i = (page - 1) * page_size + 1
    local end_i = math.min(total, start_i + page_size - 1)
    local items = {}
    for i = start_i, end_i do
        items[#items + 1] = summarize_song_item(pool[i])
    end
    return {
        plan_id = pending.id,
        filter = filter,
        page = page,
        page_size = page_size,
        total = total,
        total_pages = total_pages,
        items = items,
    }
end

-- Build JSON-serializable preview payload for interactive Import Confirmation & Pack Selection Modal
function M.build_preview_payload(plan_id, plan, source_label)
    local packs_out = {}
    for _, pk in ipairs(plan.packs or {}) do
        local pobj = pk.pack_obj or {}
        packs_out[#packs_out + 1] = {
            id = pk.id,
            name = utils.pick_localized(pobj.name_localized, pk.id),
            section = tostring(pobj.section or "custom"),
            auto_created = (pk.auto_created == true),
            has_cover = (type(pk.cover_src) == "string" and pk.cover_src ~= ""),
            notes = pk.notes or {},
        }
    end

    local ready_total = #(plan.ready_songs or {})
    local inc_total = #(plan.incomplete_songs or {})
    local total_songs = ready_total + inc_total

    -- Keep inline preview payload compact (max 50 ready + 20 incomplete inline; full access via get_preview_page!)
    local ready_out = {}
    local ready_cap = math.min(ready_total, 50)
    for i = 1, ready_cap do
        ready_out[#ready_out + 1] = summarize_song_item(plan.ready_songs[i])
    end
    local inc_out = {}
    local inc_cap = math.min(inc_total, 20)
    for i = 1, inc_cap do
        inc_out[#inc_out + 1] = summarize_song_item(plan.incomplete_songs[i])
    end

    local counts = plan.conflict_counts or {
        new = ready_total,
        same_chart_update = 0,
        id_collision = 0,
        batch_duplicate = 0,
        warnings = 0,
        bg_local = 0,
        bg_missing = 0,
        incomplete = inc_total,
        deleted_skipped = tonumber(plan.deleted_skipped_count) or 0,
    }
    local inc_breakdown = plan.incomplete_breakdown or {
        missing_aff = 0,
        missing_audio = 0,
        unmatched_shared = tonumber(plan.unmatched_shared_count) or 0,
    }
    local default_incomplete_policy = (inc_breakdown.unmatched_shared > 0 and ready_total > 0) and "skip" or "enqueue"

    return {
        plan_id = plan_id,
        source_label = tostring(source_label or ""),
        is_single_song = (total_songs == 1 and not plan.has_packlist),
        has_packlist = (plan.has_packlist == true),
        has_shared_songlist = (plan.has_shared_songlist == true),
        shared_songlist_count = tonumber(plan.shared_songlist_count) or 0,
        matched_shared_count = tonumber(plan.matched_shared_count) or 0,
        unmatched_shared_count = tonumber(plan.unmatched_shared_count) or 0,
        deleted_skipped_count = tonumber(plan.deleted_skipped_count) or 0,
        nested_archive_count = #(plan.nested_archives or {}),
        ready_total = ready_total,
        incomplete_total = inc_total,
        total_songs = total_songs,
        paginated = (ready_total > ready_cap or inc_total > inc_cap),
        counts = counts,
        incomplete_breakdown = inc_breakdown,
        import_unknown_files_default = (state.settings.import_unknown_files ~= false),
        default_incomplete_policy = default_incomplete_policy,
        packs = packs_out,
        ready_songs = ready_out,
        incomplete_songs = inc_out,
        notes = plan.notes or {},
        available_packs = list_visible_target_packs(),
    }
end

-- Prepare an import plan for interactive user review (instead of blindly committing!)
function M.prepare_plan_from_directory(dir_path, opts, on_ready)
    opts = opts or {}
    if not dir_path or dir_path == "" then
        if on_ready then on_ready(nil, "目录路径为空") end
        return false
    end
    -- Clean up any previously abandoned pending plan before starting a new one
    if state.runtime.pending_import_plan then
        M.cancel_pending_plan()
    end

    state.runtime.import_busy = true
    state.runtime.import_status = "正在扫描曲目、背景与谱面哈希..."
    state.runtime.import_progress = 20

    state.runtime.frame_queue:push(function()
        local official_packs, official_songs, existing_custom_packs = collect_official_sets()
        utils.yield_checkpoint()
        local scan = scanner.scan_directory(dir_path)
        utils.yield_checkpoint()
        state.runtime.import_progress = 55
        local plan = scanner.build_import_plan(scan, {
            official_pack_ids = official_packs,
            official_song_ids = official_songs,
            existing_custom_pack_ids = existing_custom_packs,
            default_section = state.settings.default_pack_section or "custom",
            default_pack_id = store.DEFAULT_PACK_ID,
        })
        utils.yield_checkpoint()
        state.runtime.import_progress = 80
        state.runtime.import_status = "正在校验同 ID 谱面哈希..."
        M.analyze_plan_conflicts(plan, official_songs, {})
        utils.yield_checkpoint()

        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0

        if #plan.packs == 0 and #plan.ready_songs == 0 and #plan.incomplete_songs == 0 and #plan.nested_archives == 0 then
            if opts.release_stage and ark.platform and ark.platform.release_import_stage then
                pcall(ark.platform.release_import_stage, opts.release_stage)
            end
            cleanup_import_opts_dirs(opts)
            state.notify("未在所选内容中发现谱面 (.aff)、曲目或压缩包", 3.0)
            if on_ready then on_ready(nil, "未发现可导入的谱面或曲目") end
            return
        end

        job_seq = job_seq + 1
        local pid = "plan_" .. tostring(utils.now_ms()) .. "_" .. tostring(job_seq)
        local src_label = opts.source_label or utils.basename(dir_path)
        local preview = M.build_preview_payload(pid, plan, src_label)
        state.runtime.pending_import_plan = {
            id = pid,
            plan = plan,
            opts = opts,
            source_label = src_label,
            preview = preview,
        }
        if on_ready then on_ready(preview, nil) end
    end, "prepare_import_dir", function(err)
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0
        cleanup_import_opts_dirs(opts)
        if on_ready then on_ready(nil, "扫描曲目出错: " .. tostring(err)) end
    end)
    return true
end

function M.prepare_plan_from_zip(zip_path, opts, on_ready)
    opts = opts or {}
    if arcpkg_importer.is_arcpkg_archive(zip_path) then
        return arcpkg_importer.prepare_plan(M, zip_path, opts, on_ready, nil)
    end
    if not zip_path or zip_path == "" then
        if on_ready then on_ready(nil, "压缩包路径为空") end
        return false
    end
    if not ark.platform or not ark.platform.extract_zip_secure then
        state.notify("当前运行时缺少 extract_zip_secure", 3.0)
        if on_ready then on_ready(nil, "缺少 extract_zip_secure") end
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在安全解压并解析曲目信息..."
    state.runtime.import_progress = 12

    state.runtime.frame_queue:push(function()
        local extract_dir, extract_rel = make_work_dir("unzip")
        local ok, fcount_or_err = extract_archive(zip_path, extract_dir)
        if not ok then
            if fcount_or_err ~= "unconfirmed" then cleanup_storage_rel_dir(extract_rel) end
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.runtime.import_progress = 0
            state.notify("解压失败: " .. tostring(fcount_or_err), 3.5)
            if on_ready then on_ready(nil, "解压失败: " .. tostring(fcount_or_err)) end
            return
        end
        opts.source_label = opts.source_label or utils.basename(zip_path)
        opts.cleanup_work_rel = extract_rel
        M.prepare_plan_from_directory(extract_dir, opts, on_ready)
    end, "prepare_import_zip", function(err)
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0
        if on_ready then on_ready(nil, "解压出错: " .. tostring(err)) end
    end)
    return true
end

function M.commit_pending_plan(plan_id, overrides, on_complete)
    local pending = state.runtime.pending_import_plan
    if not pending or (plan_id and plan_id ~= "" and pending.id ~= plan_id) then
        return false, "待确认的导入任务已过期，请重新选择文件"
    end
    overrides = type(overrides) == "table" and overrides or {}

    local plan = pending.plan
    local opts = pending.opts or {}
    local idx = query.ensure_index(utils.yield_checkpoint)
    local official_packs, official_songs = collect_official_sets()

    -- Validate any manual ID overrides BEFORE consuming pending_import_plan so user can fix typos!
    local song_id_overrides = type(overrides.song_id_overrides) == "table" and overrides.song_id_overrides or {}
    local song_actions = type(overrides.song_actions) == "table" and overrides.song_actions or {}
    local skipped_keys = type(overrides.skipped_keys) == "table" and overrides.skipped_keys or {}
    local update_policy = (overrides.update_policy == "skip") and "skip" or "overwrite"
    local collision_policy = (overrides.collision_policy == "skip") and "skip" or "rename"
    local incomplete_policy = (overrides.incomplete_policy == "skip") and "skip" or "enqueue"

    local claimed_final_ids = {}
    for _, ev in ipairs(plan.ready_songs or {}) do
        local key = ev.plan_key or ev.song_id
        local act = song_actions[key]
        if skipped_keys[key] == true then
            act = "skip"
        elseif not act or act == "" then
            if ev.conflict_kind == "same_chart_update" then
                act = update_policy
            elseif ev.conflict_kind == "id_collision" then
                act = collision_policy
            elseif ev.conflict_kind == "batch_duplicate" then
                act = "skip"
            else
                act = "import"
            end
        end

        if act ~= "skip" then
            local custom_id = song_id_overrides[key] or song_id_overrides[ev.song_id]
            if type(custom_id) == "string" and utils.trim(custom_id) ~= "" then
                local clean_id = utils.sanitize_id(utils.trim(custom_id), "song")
                if official_songs[clean_id] then
                    return false, "自定义 ID 与官方曲目冲突: " .. clean_id
                end
                if act ~= "overwrite" and state.data.songs[clean_id] then
                    return false, "自定义 ID 已存在，无法覆盖不同谱面: " .. clean_id
                end
                if claimed_final_ids[clean_id] then
                    return false, "本次导入中存在重复的目标 ID: " .. clean_id
                end
                ev.song_id = clean_id
                if ev.song_obj then ev.song_obj.id = clean_id end
            end
            -- Safety guard: NEVER allow an id_collision song to overwrite an existing song!
            if ev.conflict_kind == "id_collision" and state.data.songs[ev.song_id] then
                return false, "ID 碰撞曲目不可覆盖已有曲目: " .. tostring(ev.song_id)
            end
            claimed_final_ids[ev.song_id] = true
        end
        ev.resolved_action = act
    end

    state.runtime.pending_import_plan = nil

    -- Optional inline new pack creation right from the Import Confirmation modal
    local chosen_global = tostring(overrides.target_pack_id or "")
    if type(overrides.create_pack) == "table" and tostring(overrides.create_pack.id or "") ~= "" then
        local np = overrides.create_pack
        local new_pid = utils.sanitize_id(tostring(np.id), "pack")
        if new_pid ~= "" and not official_packs[new_pid] then
            local ok_cp, err_cp = store.upsert_pack({
                id = new_pid,
                pack_obj = {
                    id = new_pid,
                    name_localized = { en = tostring(np.name or new_pid), ["zh-Hans"] = tostring(np.name or new_pid) },
                    description_localized = { en = "Imported via Chart Studio", ["zh-Hans"] = "星曜曲库导入创建" },
                    section = tostring(np.section or "custom"),
                },
            })
            if not ok_cp then return false, tostring(err_cp or "创建目标曲包失败") end
            chosen_global = new_pid
        end
    end

    local per_song = type(overrides.song_pack_overrides) == "table" and overrides.song_pack_overrides or {}
    local referenced_packs = {}

    local function apply_override(ev)
        if ev.resolved_action == "skip" then return end
        local ov = per_song[ev.plan_key] or per_song[ev.song_id]
        if type(ov) ~= "string" or ov == "" then ov = chosen_global end
        if ov ~= "" and ov ~= "__keep_planned__" then
            ev.pack_id = ov
            if ev.song_obj then ev.song_obj.set = ov end
            local pk = idx.pack_by_id[ov]
            if pk and not pk.is_custom and not pk.is_hidden then
                ev.allow_existing_official_pack = true
            end
        elseif ev.resolved_action == "overwrite" and ev.matched_existing_pack and ev.matched_existing_pack ~= "" then
            -- Preserve existing pack assignment on overwrite unless user explicitly picked another pack
            if ev.raw_set == "" or ev.set_status == "unset" or ev.set_status == "official_or_arcaea" then
                ev.pack_id = ev.matched_existing_pack
                if ev.song_obj then ev.song_obj.set = ev.matched_existing_pack end
            end
        end
        referenced_packs[ev.pack_id] = true
    end

    for _, s in ipairs(plan.ready_songs or {}) do apply_override(s) end
    if incomplete_policy ~= "skip" then
        for _, s in ipairs(plan.incomplete_songs or {}) do apply_override(s) end
    end

    -- Prune auto_created packs that the user redirected away from (never create unused ghost packs!)
    local kept_packs = {}
    for _, pk in ipairs(plan.packs or {}) do
        if not pk.auto_created or referenced_packs[pk.id] then
            kept_packs[#kept_packs + 1] = pk
        end
    end
    plan.packs = kept_packs

    if referenced_packs[store.DEFAULT_PACK_ID] then
        store.ensure_default_pack()
    end

    opts.incomplete_policy = incomplete_policy
    if overrides.import_unknown_files ~= nil then
        opts.import_unknown_files = (overrides.import_unknown_files == true)
    end

    M.execute_plan(plan, opts, on_complete)
    return true
end

function M.cancel_pending_plan(plan_id)
    local pending = state.runtime.pending_import_plan
    if not pending then return true end
    if plan_id and plan_id ~= "" and pending.id ~= plan_id then return true end
    state.runtime.pending_import_plan = nil
    if pending.opts and pending.opts.release_stage and ark.platform and ark.platform.release_import_stage then
        pcall(ark.platform.release_import_stage, pending.opts.release_stage)
    end
    if pending.opts then
        cleanup_import_opts_dirs(pending.opts)
    end
    return true
end

-- Import an extracted or user-picked directory (non-interactive / dropzone / test path)
function M.import_directory(dir_path, opts, on_complete)
    opts = opts or {}
    if not dir_path or dir_path == "" then
        if on_complete then on_complete({ failed = { "目录路径为空" } }) end
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在分析目录结构..."

    state.runtime.frame_queue:push(function()
        local official_packs, official_songs, existing_custom_packs = collect_official_sets()
        utils.yield_checkpoint()
        local scan = scanner.scan_directory(dir_path)
        utils.yield_checkpoint()
        local plan = scanner.build_import_plan(scan, {
            official_pack_ids = official_packs,
            official_song_ids = official_songs,
            existing_custom_pack_ids = existing_custom_packs,
            default_section = state.settings.default_pack_section or "custom",
            default_pack_id = store.DEFAULT_PACK_ID,
        })
        utils.yield_checkpoint()
        M.analyze_plan_conflicts(plan, official_songs, {})
        utils.yield_checkpoint()
        if #plan.packs == 0 and #plan.ready_songs == 0 and #plan.incomplete_songs == 0 and #plan.nested_archives == 0 then
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            cleanup_import_opts_dirs(opts)
            state.notify("未在目录中发现谱面 (.aff)、曲目或压缩包", 3.0)
            if on_complete then on_complete({ packs_imported = 0, songs_imported = 0, songs_incomplete = 0, failed = {} }) end
            return
        end
        if #plan.packs == 0 and #plan.ready_songs > 0 then
            store.ensure_default_pack()
        end
        M.execute_plan(plan, opts, on_complete)
    end, "scan_dir")
    return true
end

-- Extract a ZIP / .arcpkg securely and run smart import
function M.import_zip(zip_path, opts, on_complete)
    opts = opts or {}
    if arcpkg_importer.is_arcpkg_archive(zip_path) then
        local aopts = utils.shallow_copy(opts)
        aopts.auto_commit_arcpkg = true
        aopts.source_label = aopts.source_label or utils.basename(zip_path)
        return arcpkg_importer.prepare_plan(M, zip_path, aopts, nil, on_complete)
    end
    if not zip_path or zip_path == "" then return false end
    if not ark.platform or not ark.platform.extract_zip_secure then
        state.notify("当前运行时缺少 extract_zip_secure", 3.0)
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在安全解压压缩包..."

    state.runtime.frame_queue:push(function()
        local extract_dir, extract_rel = make_work_dir("unzip")
        local ok, fcount_or_err = extract_archive(zip_path, extract_dir)
        if not ok then
            if fcount_or_err ~= "unconfirmed" then cleanup_storage_rel_dir(extract_rel) end
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.notify("解压失败: " .. tostring(fcount_or_err), 3.5)
            if on_complete then on_complete({ failed = { tostring(fcount_or_err) } }) end
            return
        end
        opts.cleanup_work_rel = extract_rel
        M.import_directory(extract_dir, opts, on_complete)
    end, "extract_zip")
    return true
end

-- Discard one incomplete draft and clean its managed storage directory
function M.discard_incomplete(draft_index)
    local draft = state.data.incomplete_queue[draft_index]
    if not draft then return false, "条目不存在" end
    if draft.managed_rel_dir then
        cleanup_storage_rel_dir(draft.managed_rel_dir)
    end
    table.remove(state.data.incomplete_queue, draft_index)
    state.save(true)
    return true
end

-- Clear all incomplete drafts and wipe studio_incomplete/ managed storage
function M.clear_incomplete_queue()
    local count = #(state.data.incomplete_queue or {})
    for _, draft in ipairs(state.data.incomplete_queue or {}) do
        if draft.managed_rel_dir then
            cleanup_storage_rel_dir(draft.managed_rel_dir)
        end
    end
    cleanup_storage_rel_dir("studio_incomplete")
    state.data.incomplete_queue = {}
    state.save(true)
    return count
end

-- Complete an entry from state.data.incomplete_queue after user supplies missing info/assets
function M.complete_incomplete(draft_index, updates, on_complete)
    local draft = state.data.incomplete_queue[draft_index]
    if not draft then return false, "待补全条目不存在" end

    local song_obj = utils.deep_copy(draft.song_obj or {})
    local assets = utils.deep_copy(draft.assets or { aff_files = {} })

    if updates then
        if updates.song_id and updates.song_id ~= "" then song_obj.id = updates.song_id end
        if updates.title and updates.title ~= "" then
            song_obj.title_localized = song_obj.title_localized or {}
            song_obj.title_localized.en = updates.title
            song_obj.title_localized["zh-Hans"] = updates.title
        end
        if updates.artist and updates.artist ~= "" then song_obj.artist = updates.artist end
        if updates.bpm and updates.bpm ~= "" then
            song_obj.bpm = updates.bpm
            song_obj.bpm_base = tonumber(updates.bpm:match("(%d+%.?%d*)")) or song_obj.bpm_base or 120
        end
        if updates.pack_id and updates.pack_id ~= "" then song_obj.set = updates.pack_id end
        if updates.aff_path and updates.aff_path ~= "" then
            assets.aff_files = assets.aff_files or {}
            assets.aff_files[tonumber(updates.rating_class) or 2] = updates.aff_path
        end
        if updates.audio_path and updates.audio_path ~= "" then
            assets.audio_file = updates.audio_path
        end
        if updates.jacket_path and updates.jacket_path ~= "" then
            assets.jacket_file = updates.jacket_path
        end
        if updates.bg_path and updates.bg_path ~= "" then
            assets.bg_file = updates.bg_path
        end
    end

    local official_packs, official_songs = collect_official_sets()
    local available_bg_set, bg_probe_available = scanner.build_available_bg_set()
    local eval = repair.repair_and_validate_song(song_obj, assets, {
        official_song_ids = official_songs,
        official_pack_ids = official_packs,
        default_pack_id = store.DEFAULT_PACK_ID,
        folder_name = song_obj.id or draft.id,
        available_bg_set = available_bg_set,
        bg_probe_available = bg_probe_available,
    })
    eval.assets = assets

    if not eval.ok_min_playable then
        draft.song_obj = eval.song_obj
        draft.assets = assets
        draft.missing_required = eval.missing_required
        state.save(true)
        return false, "仍缺少必要文件: " .. table.concat(eval.missing_required, " / ")
    end

    -- Check AFF-hash chain so completing an incomplete song also respects collision rules!
    local mini_plan = { ready_songs = { eval }, incomplete_songs = {} }
    M.analyze_plan_conflicts(mini_plan, official_songs, {})
    local is_update = (eval.conflict_kind == "same_chart_update")

    store.ensure_default_pack()
    local staged_rec, serr = stage_and_commit_song(eval, {
        import_unknown_files = (state.settings.import_unknown_files ~= false),
    })
    if not staged_rec then return false, serr end
    local ok, uerr = store.upsert_song(staged_rec, is_update)
    if not ok then return false, uerr end

    if draft.managed_rel_dir then
        cleanup_storage_rel_dir(draft.managed_rel_dir)
    end
    table.remove(state.data.incomplete_queue, draft_index)
    state.save(true)
    query.invalidate()
    state.notify("已补全并导入曲目: " .. eval.song_id, 2.8)
    if on_complete then on_complete(eval) end
    return true, eval
end

-- Dropzone management + watch_store auto-detection
function M.ensure_dropzone()
    if not ark or not ark.platform or not ark.platform.ensure_import_dropzone then return "" end
    local ok, dz = pcall(ark.platform.ensure_import_dropzone)
    if ok and type(dz) == "string" and dz ~= "" then
        state.runtime.dropzone_path = dz
        return dz
    end
    return ""
end

function M.count_dropzone_items()
    local dz = state.runtime.dropzone_path
    if dz == "" then dz = M.ensure_dropzone() end
    if dz == "" or not ark.platform.import_entries then return 0, {} end
    local entries = ark.platform.import_entries(dz)
    if type(entries) ~= "table" then return 0, {} end
    local items = {}
    for name, kind in pairs(entries) do
        if name:sub(1, 1) ~= "." and name ~= "__MACOSX" then
            items[#items + 1] = { name = name, kind = kind, path = utils.join_path(dz, name) }
        end
    end
    table.sort(items, function(a, b) return a.name < b.name end)
    state.runtime.dropzone_pending_count = #items
    return #items, items
end

function M.import_dropzone(on_complete)
    local count, items = M.count_dropzone_items()
    if count == 0 then
        state.notify("暂存目录 (dropzone) 中暂无待导入文件", 2.5)
        if on_complete then on_complete({ packs_imported = 0, songs_imported = 0, songs_incomplete = 0, failed = {} }) end
        return false
    end
    local has_loose = false
    for _, it in ipairs(items) do
        local ext = utils.ext_lower(it.name)
        if it.kind == "file" and (ext == "zip" or ext == "arcpkg") then
            M.import_zip(it.path, {}, on_complete)
        else
            has_loose = true
        end
    end
    if has_loose then
        M.import_directory(state.runtime.dropzone_path, {}, on_complete)
    end
    return true
end

function M.setup_dropzone_watch(on_change)
    M.teardown_dropzone_watch()
    if not state.settings.watch_dropzone then return end
    if not ark or not ark.platform or not ark.platform.watch_store then return end
    local dz = M.ensure_dropzone()
    if dz == "" then return end
    M.count_dropzone_items()
    local ok, wid = pcall(ark.platform.watch_store, {
        key = "chart_studio_dropzone",
        path = dz,
        poll_interval_ms = 2000,
        recursive = false,
        emit_initial = false,
    }, function(ev)
        M.count_dropzone_items()
        if ev and type(ev.added) == "table" and #ev.added > 0 then
            state.notify("检测到 dropzone 新增 " .. #ev.added .. " 个待导入项，可在导入中心一键导入", 3.5)
            if on_change then on_change(ev) end
        end
    end)
    if ok and wid and wid ~= 0 then
        state.runtime.dropzone_watch_id = wid
    end
end

function M.teardown_dropzone_watch()
    if state.runtime.dropzone_watch_id ~= 0 and ark and ark.platform and ark.platform.unwatch_store then
        pcall(ark.platform.unwatch_store, state.runtime.dropzone_watch_id)
    end
    state.runtime.dropzone_watch_id = 0
end

-- Interactive OS pickers (SAF / iOS Files)
function M.pick_and_import_zip(on_complete)
    if not ark.platform or not ark.platform.pick_file then
        state.notify("当前平台不支持系统文件选择器，请将压缩包放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_file("*/*", function(ok, staged_path, err)
        if not ok or not staged_path or staged_path == "" then
            if err and err ~= "" then state.notify("文件选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.import_zip(staged_path, { release_stage = utils.dirname(staged_path) }, on_complete)
    end)
end

function M.pick_and_import_directory(on_complete)
    if not ark.platform or not ark.platform.pick_directory then
        state.notify("当前平台不支持目录选择器，请将曲包文件夹放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_directory(function(ok, staged_dir, err)
        if not ok or not staged_dir or staged_dir == "" then
            if err and err ~= "" then state.notify("目录选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.import_directory(staged_dir, { release_stage = staged_dir }, on_complete)
    end)
end

function M.pick_and_prepare_zip(on_ready)
    if not ark.platform or not ark.platform.pick_file then
        state.notify("当前平台不支持系统文件选择器，请将压缩包放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_file("*/*", function(ok, staged_path, err)
        if not ok or not staged_path or staged_path == "" then
            if err and err ~= "" then state.notify("文件选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.prepare_plan_from_zip(staged_path, {
            release_stage = utils.dirname(staged_path),
            source_label = utils.basename(staged_path),
        }, on_ready)
    end)
end

function M.pick_and_prepare_directory(on_ready)
    if not ark.platform or not ark.platform.pick_directory then
        state.notify("当前平台不支持目录选择器，请将曲包文件夹放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_directory(function(ok, staged_dir, err)
        if not ok or not staged_dir or staged_dir == "" then
            if err and err ~= "" then state.notify("目录选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.prepare_plan_from_directory(staged_dir, {
            release_stage = staged_dir,
            source_label = utils.basename(staged_dir),
        }, on_ready)
    end)
end

return M
