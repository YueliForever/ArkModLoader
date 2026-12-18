-- =============================================================================
-- importer/scanner.lua — Multi-level nested directory & archive structure
-- analyzer. Automatically discovers packlist, shared/per-song songlists,
-- multi-song folders, nested wrappers, covers, charts, audio, jackets, BGs
-- (real-time package BG check + <songlist.bg> / bg / background matching),
-- dl_<id> folders, deleted-song filtering, and full-folder unknown files.
-- =============================================================================

local utils = require("core.utils")
local repair = require("importer.songlist_repair")

local M = {}

local MAX_DEPTH = 8
local MAX_DIRS = 2048
local MAX_ASSET_SUBDIR_DEPTH = 4
local MAX_SONG_EXTRA_FILES = 512

local IGNORED_NAMES = {
    ["__MACOSX"] = true,
    [".DS_Store"] = true,
    ["Thumbs.db"] = true,
    [".git"] = true,
    [".ark_manifest.sha256"] = true,
}

local IMG_EXT = { jpg = true, jpeg = true, png = true, webp = true }
local ARCHIVE_EXT = { zip = true, arcpkg = true }

local DIFF_ALIAS = {
    ["0"] = 0, pst = 0, past = 0, easy = 0,
    ["1"] = 1, prs = 1, present = 1, normal = 1,
    ["2"] = 2, ftr = 2, future = 2, hard = 2,
    ["3"] = 3, byd = 3, beyond = 3,
    ["4"] = 4, etr = 4, eternal = 4,
}

local function is_ignored(name)
    if not name or name == "" then return true end
    if IGNORED_NAMES[name] then return true end
    if name:sub(1, 2) == "._" then return true end
    return false
end

local function is_packlist_name(low)
    return low == "packlist" or low == "packlist.json" or low == "packinfo.json"
end

local function is_songlist_name(low)
    return low == "songlist" or low == "songlist.json" or low == "slst" or low == "songinfo.json"
end

-- Build single-shot lookup set of available game package BGs using 3.2.0-beta APIs only
-- (calls ark.vfs.list_assets ONCE per import scan — zero O(N) per-song describe_asset JNI calls!).
function M.build_available_bg_set()
    local set = {}
    local count = 0
    if not (ark and ark.vfs and ark.vfs.list_assets) then
        return set, false
    end
    local function absorb(list)
        if type(list) ~= "table" then return end
        for _, p in ipairs(list) do
            if type(p) == "string" and p ~= "" then
                local low = utils.lower_ascii(p)
                local stem = low:match("^img/bg/1080/(.+)%.[^%.]+$")
                    or low:match("^img/bg/720/(.+)%.[^%.]+$")
                    or low:match("^img/bg/(.+)%.[^%.]+$")
                if stem and stem ~= "" and not stem:find("/", 1, true) then
                    if not set[stem] then
                        set[stem] = true
                        count = count + 1
                    end
                end
            end
        end
    end
    local ok1, list1 = pcall(ark.vfs.list_assets, "img/bg", { recursive = true, limit = 4096 })
    if ok1 then absorb(list1) end
    if count == 0 then
        local ok2, list2 = pcall(ark.vfs.list_assets, "img/bg/1080", { recursive = false, limit = 4096 })
        if ok2 then absorb(list2) end
        local ok3, list3 = pcall(ark.vfs.list_assets, "img/bg", { recursive = false, limit = 4096 })
        if ok3 then absorb(list3) end
    end
    return set, (count > 0)
end

-- Classify files inside a single directory into structured Arcaea song assets.
-- Note: `other_imgs` is preserved alongside `base_jacket` (jacket fallback from `other_imgs`
-- is deferred until AFTER songlist.bg matching so a custom `<bg_name>.jpg` is NEVER misread as jacket!).
local function classify_song_dir(dir_path, file_names)
    local aff_files = {}
    local extra_affs = {}
    local audio_files = {}
    local base_audio = nil
    local preview_audio = nil
    local other_oggs = {}
    local wav_files = {}
    local specialscene_file = nil
    local jacket_files = {}
    local small_jacket_files = {}
    local base_jacket = nil
    local small_jacket = nil
    local bg_file = nil
    local bg_files = {}
    local other_imgs = {}
    local all_img_files = {}
    local songlist_name = nil
    local canonical_used = {}

    table.sort(file_names)
    for _, name in ipairs(file_names) do
        local low = utils.lower_ascii(name)
        local ext = utils.ext_lower(low)
        local stem = utils.strip_ext(low)

        if is_songlist_name(low) then
            if not songlist_name or low == "songlist" or low == "songlist.json" then
                songlist_name = name
            end
            canonical_used[name] = true
        elseif ext == "aff" then
            local rc = DIFF_ALIAS[stem]
            if rc ~= nil and not aff_files[rc] then
                aff_files[rc] = name
                canonical_used[name] = true
            else
                local tail = stem:match("_([a-z0-9]+)$")
                local rc2 = tail and DIFF_ALIAS[tail]
                if rc2 ~= nil and not aff_files[rc2] then
                    aff_files[rc2] = name
                    canonical_used[name] = true
                else
                    extra_affs[#extra_affs + 1] = name
                end
            end
        elseif ext == "ogg" then
            if stem == "base" then
                base_audio = name
                canonical_used[name] = true
            elseif stem == "preview" or stem:find("preview", 1, true) then
                preview_audio = name
                canonical_used[name] = true
            elseif DIFF_ALIAS[stem] ~= nil then
                audio_files[DIFF_ALIAS[stem]] = name
                canonical_used[name] = true
            else
                other_oggs[#other_oggs + 1] = name
            end
        elseif ext == "wav" then
            wav_files[#wav_files + 1] = name
        elseif low == "specialscene.json" or low == "specialscene" then
            specialscene_file = name
            canonical_used[name] = true
        elseif IMG_EXT[ext] then
            all_img_files[#all_img_files + 1] = name
            if stem == "base" or stem == "1080_base" or stem == "jacket" or stem == "cover" then
                if not base_jacket or stem == "base" or stem == "1080_base" then
                    base_jacket = name
                end
                canonical_used[name] = true
            elseif stem == "base_256" or stem == "1080_base_256" then
                small_jacket = name
                canonical_used[name] = true
            elseif stem:match("^[0-4]_256$") then
                small_jacket_files[tonumber(stem:sub(1, 1))] = name
                canonical_used[name] = true
            elseif stem:match("^1080_[0-4]_256$") then
                small_jacket_files[tonumber(stem:sub(6, 6))] = name
                canonical_used[name] = true
            elseif stem:match("^[0-4]$") then
                jacket_files[tonumber(stem)] = name
                canonical_used[name] = true
            elseif stem:match("^1080_[0-4]$") then
                jacket_files[tonumber(stem:sub(6, 6))] = name
                canonical_used[name] = true
            elseif stem == "bg" or stem == "background" or stem:find("bg", 1, true) == 1 or stem:find("_bg", 1, true) then
                local brc = stem:match("bg_([0-4])$")
                if brc then
                    bg_files[tonumber(brc)] = name
                elseif not bg_file or stem == "bg" or stem == "background" then
                    bg_file = name
                end
                canonical_used[name] = true
            else
                other_imgs[#other_imgs + 1] = name
            end
        end
    end

    -- Assign unrecognized .aff files to FTR(2) -> BYD(3) -> ETR(4) -> PRS(1) -> PST(0)
    local fallback_order = { 2, 3, 4, 1, 0 }
    for _, fname in ipairs(extra_affs) do
        for _, rc in ipairs(fallback_order) do
            if not aff_files[rc] then
                aff_files[rc] = fname
                canonical_used[fname] = true
                break
            end
        end
    end

    if not base_audio then
        for _, rc in ipairs({ 2, 0, 1, 3, 4 }) do
            if audio_files[rc] then
                base_audio = audio_files[rc]
                break
            end
        end
    end
    if not base_audio and #other_oggs > 0 then
        base_audio = other_oggs[1]
        canonical_used[base_audio] = true
    end

    local sfx_files = {}
    for _, fname in ipairs(wav_files) do
        sfx_files[#sfx_files + 1] = fname
    end
    for _, fname in ipairs(other_oggs) do
        if fname ~= base_audio then
            sfx_files[#sfx_files + 1] = fname
        end
    end

    local aff_count = 0
    for rc = 0, 4 do
        if aff_files[rc] then aff_count = aff_count + 1 end
    end

    local all_rel_files = {}
    local unknown_files = {}
    for _, name in ipairs(file_names) do
        all_rel_files[#all_rel_files + 1] = name
        if not canonical_used[name] then
            unknown_files[#unknown_files + 1] = name
        end
    end

    return {
        dir = dir_path,
        folder_name = utils.basename(dir_path),
        songlist_name = songlist_name,
        aff_count = aff_count,
        aff_files = aff_files,
        audio_file = base_audio,
        preview_audio = preview_audio,
        audio_files = audio_files,
        sfx_files = sfx_files,
        specialscene_file = specialscene_file,
        jacket_file = base_jacket,
        small_jacket_file = small_jacket,
        jacket_files = jacket_files,
        small_jacket_files = small_jacket_files,
        bg_file = bg_file,
        bg_files = bg_files,
        other_imgs = other_imgs,
        all_img_files = all_img_files,
        all_rel_files = all_rel_files,
        unknown_files = unknown_files,
    }
end

-- Check if a subdirectory contains its own .aff/songlist/packlist (making it a child song/pack dir)
-- or is purely an asset subfolder (e.g. sfx/, storyboard/, extra/) belonging to its parent song!
local function collect_song_asset_subdirs(song_dir, subdirs, reader)
    local child_song_dirs = {}
    local extra_rel_files = {}
    local function walk_asset_sub(rel_prefix, full_dir, depth)
        if depth > MAX_ASSET_SUBDIR_DEPTH or #extra_rel_files >= MAX_SONG_EXTRA_FILES then return end
        local entries = reader.list_entries(full_dir)
        if type(entries) ~= "table" then return end
        local names = {}
        for nm in pairs(entries) do
            if not is_ignored(nm) then names[#names + 1] = nm end
        end
        table.sort(names)
        for _, nm in ipairs(names) do
            if #extra_rel_files >= MAX_SONG_EXTRA_FILES then return end
            local kind = entries[nm]
            local rel = rel_prefix .. "/" .. nm
            if kind == "file" then
                extra_rel_files[#extra_rel_files + 1] = rel
            elseif kind == "directory" then
                walk_asset_sub(rel, utils.join_path(full_dir, nm), depth + 1)
            end
        end
    end

    for _, sub in ipairs(subdirs) do
        local sub_full = utils.join_path(song_dir, sub)
        local sub_entries = reader.list_entries(sub_full)
        local looks_like_song_or_pack = false
        if type(sub_entries) == "table" then
            for nm, kind in pairs(sub_entries) do
                if kind == "file" and not is_ignored(nm) then
                    local low = utils.lower_ascii(nm)
                    local ext = utils.ext_lower(low)
                    if ext == "aff" or is_songlist_name(low) or is_packlist_name(low) or ARCHIVE_EXT[ext] then
                        looks_like_song_or_pack = true
                        break
                    end
                end
            end
        end
        if looks_like_song_or_pack then
            child_song_dirs[#child_song_dirs + 1] = sub
        else
            walk_asset_sub(sub, sub_full, 1)
        end
    end
    return child_song_dirs, extra_rel_files
end

-- Match local BG files against songlist.bg / difficulties[rc].bg AFTER pairing metadata,
-- then finalize jacket fallback from remaining non-BG images so custom BGs NEVER turn into jackets!
local function resolve_song_bg_and_jacket(sdir, raw_meta, available_bg_set, bg_probe_available)
    if type(sdir) ~= "table" then return end
    local other_imgs = sdir.other_imgs or {}
    local bg_claimed = {}

    local function find_image_by_stem(target_bg)
        if type(target_bg) ~= "string" or target_bg == "" then return nil end
        local want = utils.lower_ascii(utils.strip_ext(target_bg))
        if want == "" then return nil end
        -- Search other_imgs first, then all_img_files (skipping explicit jacket names base/0..4)
        for _, fname in ipairs(other_imgs) do
            local st = utils.lower_ascii(utils.strip_ext(fname))
            if st == want or st == ("1080_" .. want) then
                return fname
            end
        end
        for _, fname in ipairs(sdir.all_img_files or {}) do
            local st = utils.lower_ascii(utils.strip_ext(fname))
            if st == want or st == ("1080_" .. want) then
                if st ~= "base" and st ~= "1080_base" and not st:match("^[0-4]$") then
                    return fname
                end
            end
        end
        return nil
    end

    local function in_package(bg_name)
        if type(bg_name) ~= "string" or bg_name == "" then return false end
        local low = utils.lower_ascii(bg_name)
        if available_bg_set and available_bg_set[low] ~= nil then
            return available_bg_set[low] == true
        end
        -- Feature-gated 3.2.1+ O(1) VFS exists fast probe (disabled automatically on 3.2.0-beta).
        if ark and ark.vfs and type(ark.vfs.exists) == "function" then
            local found = false
            for _, cand in ipairs({
                "img/bg/1080/" .. low .. ".jpg",
                "img/bg/1080/" .. low .. ".png",
                "img/bg/" .. low .. ".jpg",
                "img/bg/" .. low .. ".png",
            }) do
                local ok_e, ex = pcall(ark.vfs.exists, cand)
                if ok_e and ex == true then
                    found = true
                    break
                end
            end
            if available_bg_set then available_bg_set[low] = found end
            if found then return true end
        end
        if not bg_probe_available then
            if low == "base_light" or low == "base_conflict" or low == "single_light"
                or low == "single_conflict" or low == "single2_light" or low == "single2_conflict" then
                return true
            end
        end
        return false
    end

    -- 1. Main song.bg matching when absent from package
    local meta_bg = (type(raw_meta) == "table" and type(raw_meta.bg) == "string") and utils.trim(raw_meta.bg) or ""
    if meta_bg ~= "" and not in_package(meta_bg) then
        local exact_img = find_image_by_stem(meta_bg)
        if exact_img then
            sdir.bg_file = exact_img
            sdir.bg_auto_matched_missing = true
            bg_claimed[exact_img] = true
        elseif sdir.bg_file and sdir.bg_file ~= "" then
            sdir.bg_auto_matched_missing = true
            bg_claimed[sdir.bg_file] = true
        end
    elseif meta_bg == "" and sdir.bg_file and sdir.bg_file ~= "" then
        sdir.bg_auto_matched_missing = true
        bg_claimed[sdir.bg_file] = true
    elseif meta_bg ~= "" and in_package(meta_bg) then
        -- Native package BG exists: mark if a generic bg.* was discovered so repair can decide cleanly
        if sdir.bg_file and sdir.bg_file ~= "" then
            sdir.bg_auto_matched_missing = true
        end
    end

    -- 2. Per-difficulty difficulties[rc].bg matching
    if type(raw_meta) == "table" and type(raw_meta.difficulties) == "table" then
        sdir.bg_files = sdir.bg_files or {}
        for _, d in ipairs(raw_meta.difficulties) do
            if type(d) == "table" and type(d.bg) == "string" and d.bg ~= "" then
                local rc = tonumber(d.ratingClass ~= nil and d.ratingClass or d.rating_class)
                if rc and rc >= 0 and rc <= 4 and not in_package(d.bg) then
                    local img = find_image_by_stem(d.bg)
                    if img then
                        sdir.bg_files[rc] = img
                        bg_claimed[img] = true
                    end
                end
            end
        end
    end

    -- 3. Finalize base_jacket fallback ONLY from non-BG unclaimed images
    if not sdir.jacket_file or sdir.jacket_file == "" then
        for _, fname in ipairs(other_imgs) do
            if not bg_claimed[fname] then
                sdir.jacket_file = fname
                break
            end
        end
    end

    -- Rebuild unknown_files excluding newly claimed BG/jacket files
    local consumed = {}
    if sdir.bg_file then consumed[sdir.bg_file] = true end
    if sdir.jacket_file then consumed[sdir.jacket_file] = true end
    for _, fname in pairs(sdir.bg_files or {}) do consumed[fname] = true end
    local filtered_unknown = {}
    for _, rel in ipairs(sdir.unknown_files or {}) do
        if not consumed[rel] then
            filtered_unknown[#filtered_unknown + 1] = rel
        end
    end
    sdir.unknown_files = filtered_unknown
end

-- Recursively scan a staged or mod-data directory (using custom reader callbacks for unit-testability!)
-- reader (optional) = { list_entries(dir) -> {[name]="file"|"directory"}, read_text(dir, rel) -> str?, err? }
function M.scan_directory(root_dir, reader)
    reader = reader or {
        list_entries = function(d)
            if not ark or not ark.platform or not ark.platform.import_entries then return nil, "import_entries unavailable" end
            return ark.platform.import_entries(d)
        end,
        read_text = function(d, rel)
            if not ark or not ark.platform or not ark.platform.read_import_text then return nil, "read_import_text unavailable" end
            return ark.platform.read_import_text(d, rel)
        end,
    }

    local function read_and_parse_json(dir, fname, label)
        local raw, rerr = reader.read_text(dir, fname)
        if type(raw) ~= "string" then
            local msg = (rerr and tostring(rerr) ~= "")
                and string.format("%s 读取失败 (%s): %s", label, fname, tostring(rerr))
                or string.format("%s 读取失败 (%s)", label, fname)
            return nil, "failed", msg
        end
        if raw == "" then
            return nil, "failed", label .. " 文件为空 (" .. fname .. ")"
        end
        return repair.parse_tolerant(raw)
    end

    root_dir = utils.norm_path(root_dir)
    local result = {
        root_dir = root_dir,
        packlists = {},          -- { { dir, file, parsed, mode, note, packs } }
        shared_songlists = {},   -- { { dir, file, parsed, mode, note, songs } }
        song_dirs = {},          -- array of classified song dir descriptors
        pack_cover_candidates = {}, -- array of { dir, file, full_path, stem }
        nested_archives = {},    -- array of full paths to nested .zip/.arcpkg
        total_files = 0,
        total_dirs = 0,
        warnings = {},
    }

    local queue = { { dir = root_dir, depth = 0 } }
    local head = 1

    while head <= #queue and result.total_dirs < MAX_DIRS do
        local cur = queue[head]
        head = head + 1
        result.total_dirs = result.total_dirs + 1
        if result.total_dirs % 4 == 0 then utils.yield_checkpoint() end

        local entries, list_err = reader.list_entries(cur.dir)
        if type(entries) ~= "table" then
            if list_err and tostring(list_err) ~= "" then
                result.warnings[#result.warnings + 1] = "扫描目录失败 (" .. utils.basename(cur.dir) .. "): " .. tostring(list_err)
            end
        else
            local subdirs = {}
            local files = {}
            for name, kind in pairs(entries) do
                if not is_ignored(name) then
                    if kind == "directory" then
                        subdirs[#subdirs + 1] = name
                    elseif kind == "file" then
                        files[#files + 1] = name
                        result.total_files = result.total_files + 1
                    end
                end
            end
            table.sort(subdirs)
            table.sort(files)

            local dir_classified = classify_song_dir(cur.dir, files)

            -- Pre-parse songlist when present so we never misclassify an aggregated songs/ parent dir
            -- as a single song folder just because a stray .ogg or test file sits beside songlist!
            local parsed_sl, sl_mode, sl_note, sl_songs = nil, nil, nil, {}
            if dir_classified.songlist_name then
                parsed_sl, sl_mode, sl_note = read_and_parse_json(cur.dir, dir_classified.songlist_name, "songlist")
                sl_songs = repair.extract_songs(parsed_sl)
                if sl_mode == "failed" and sl_note then
                    result.warnings[#result.warnings + 1] = sl_note
                end
            end

            local is_aggregated_parent = (#subdirs > 0) and (
                (#sl_songs > 1)
                or (dir_classified.songlist_name ~= nil and dir_classified.aff_count == 0)
            )
            local is_song_dir = (not is_aggregated_parent) and (
                (dir_classified.aff_count > 0)
                or (dir_classified.audio_file ~= nil and dir_classified.songlist_name ~= nil)
            )

            for _, fname in ipairs(files) do
                local low = utils.lower_ascii(fname)
                local ext = utils.ext_lower(low)
                if is_packlist_name(low) then
                    local parsed, mode, note = read_and_parse_json(cur.dir, fname, "packlist")
                    if mode == "failed" and note then
                        result.warnings[#result.warnings + 1] = note
                    end
                    result.packlists[#result.packlists + 1] = {
                        dir = cur.dir,
                        file = fname,
                        parsed = parsed,
                        mode = mode,
                        note = note,
                        packs = repair.extract_packs(parsed),
                    }
                elseif ARCHIVE_EXT[ext] then
                    result.nested_archives[#result.nested_archives + 1] = utils.join_path(cur.dir, fname)
                elseif IMG_EXT[ext] and not is_song_dir then
                    result.pack_cover_candidates[#result.pack_cover_candidates + 1] = {
                        dir = cur.dir,
                        file = fname,
                        full_path = utils.join_path(cur.dir, fname),
                        stem = utils.strip_ext(low),
                    }
                end
            end

            local next_subdirs = subdirs
            if is_song_dir then
                if dir_classified.songlist_name then
                    dir_classified.local_songlist = {
                        file = dir_classified.songlist_name,
                        parsed = parsed_sl,
                        mode = sl_mode,
                        note = sl_note,
                        songs = sl_songs,
                    }
                end
                if #subdirs > 0 then
                    local child_song_subs, extra_sub_files = collect_song_asset_subdirs(cur.dir, subdirs, reader)
                    next_subdirs = child_song_subs
                    for _, rel in ipairs(extra_sub_files) do
                        dir_classified.all_rel_files[#dir_classified.all_rel_files + 1] = rel
                        dir_classified.unknown_files[#dir_classified.unknown_files + 1] = rel
                        result.total_files = result.total_files + 1
                    end
                end
                result.song_dirs[#result.song_dirs + 1] = dir_classified
            elseif dir_classified.songlist_name then
                result.shared_songlists[#result.shared_songlists + 1] = {
                    dir = cur.dir,
                    file = dir_classified.songlist_name,
                    parsed = parsed_sl,
                    mode = sl_mode,
                    note = sl_note,
                    songs = sl_songs,
                }
            end

            if cur.depth < MAX_DEPTH then
                for _, sub in ipairs(next_subdirs) do
                    queue[#queue + 1] = {
                        dir = utils.join_path(cur.dir, sub),
                        depth = cur.depth + 1,
                    }
                end
            end
        end
    end

    if result.total_dirs >= MAX_DIRS then
        result.warnings[#result.warnings + 1] = "目录数量超过扫描上限 (" .. MAX_DIRS .. ")，部分深层目录已跳过"
    end

    return result
end

-- Match a pack_id to the best candidate cover image discovered during scan
function M.match_pack_cover(pack_id, original_pack_id, cover_candidates)
    if type(cover_candidates) ~= "table" or #cover_candidates == 0 then return nil end
    local targets = {}
    for _, id in ipairs({ original_pack_id, pack_id }) do
        if type(id) == "string" and id ~= "" then
            local lid = utils.lower_ascii(id)
            targets["1080_select_" .. lid] = 100
            targets["select_" .. lid] = 95
            targets[lid] = 90
            targets["pack_" .. lid] = 85
            targets[lid .. "_cover"] = 80
        end
    end
    local best, best_score = nil, 0
    for _, c in ipairs(cover_candidates) do
        local sc = targets[c.stem] or 0
        if sc == 0 and #cover_candidates == 1 and (c.stem == "cover" or c.stem == "pack" or c.stem == "pack_cover") then
            sc = 60
        end
        if sc > best_score then
            best_score = sc
            best = c.full_path
        end
    end
    return best
end

-- Build a complete import plan from a scan result, pairing packlist entries, shared songlist entries,
-- per-song folders (including dl_<id>), real-time BG availability, AFF BPM/difficulty inference,
-- deleted-entry filtering, and separating directly-importable vs incomplete songs!
function M.build_import_plan(scan, opts)
    opts = opts or {}
    local reader = opts.reader or {
        read_text = function(d, rel)
            if not ark or not ark.platform or not ark.platform.read_import_text then return nil end
            return ark.platform.read_import_text(d, rel)
        end,
    }

    local official_pack_ids = opts.official_pack_ids or {}
    local official_song_ids = opts.official_song_ids or {}
    local existing_custom_pack_ids = opts.existing_custom_pack_ids or {}
    local default_section = opts.default_section or "custom"
    local default_pack_id = opts.default_pack_id or "chart_studio_custom"

    local available_bg_set = opts.available_bg_set
    local bg_probe_available = opts.bg_probe_available
    if available_bg_set == nil then
        available_bg_set, bg_probe_available = M.build_available_bg_set()
    end

    local plan = {
        packs = {},            -- repaired pack plans
        pack_id_remap = {},    -- original_pack_id -> final_pack_id
        ready_songs = {},      -- songs meeting minimum playable requirements
        incomplete_songs = {}, -- songs missing required assets (or zero aff/audio)
        nested_archives = scan.nested_archives or {},
        notes = {},
        has_packlist = #(scan.packlists or {}) > 0,
        packlist_count = #(scan.packlists or {}),
        has_shared_songlist = #(scan.shared_songlists or {}) > 0,
        shared_songlist_count = 0,
        matched_shared_count = 0,
        unmatched_shared_count = 0,
        deleted_skipped_count = 0,
        duplicate_shared_id_count = 0,
        bg_probe_available = (bg_probe_available == true),
    }

    -- Propagate scanner warnings (read errors, MAX_DIRS truncation, etc.) into plan.notes
    for _, w in ipairs(scan.warnings or {}) do
        plan.notes[#plan.notes + 1] = "告警: " .. tostring(w)
    end

    -- 1. Collect & repair packs from all discovered packlists
    local seen_pack = {}
    for _, pl in ipairs(scan.packlists or {}) do
        if pl.note and pl.mode ~= "failed" then plan.notes[#plan.notes + 1] = "packlist: " .. pl.note end
        for _, raw_pack in ipairs(pl.packs or {}) do
            local rep = repair.repair_pack_entry(raw_pack, {
                default_section = default_section,
                official_pack_ids = official_pack_ids,
                fallback_name = utils.basename(pl.dir),
            })
            if not seen_pack[rep.id] then
                seen_pack[rep.id] = true
                if rep.original_id ~= "" then
                    plan.pack_id_remap[rep.original_id] = rep.id
                end
                plan.pack_id_remap[rep.id] = rep.id
                rep.cover_src = M.match_pack_cover(rep.id, rep.original_id, scan.pack_cover_candidates)
                plan.packs[#plan.packs + 1] = rep
            end
        end
    end

    -- 2. Index shared songlist metadata by lowercase raw id AND sanitized id, filtering deleted: true
    local shared_by_id = {}
    local shared_by_sanitized = {}
    local shared_list_order = {}
    for _, sl in ipairs(scan.shared_songlists or {}) do
        if sl.note and sl.mode ~= "failed" then plan.notes[#plan.notes + 1] = "songlist: " .. sl.note end
        for _, s in ipairs(sl.songs or {}) do
            if type(s) == "table" and s.id then
                if s.deleted == true then
                    plan.deleted_skipped_count = plan.deleted_skipped_count + 1
                else
                    local key = utils.lower_ascii(tostring(s.id))
                    local skey = utils.sanitize_id(key, "song")
                    if shared_by_id[key] then
                        plan.duplicate_shared_id_count = plan.duplicate_shared_id_count + 1
                    else
                        shared_list_order[#shared_list_order + 1] = s
                    end
                    shared_by_id[key] = s
                    if not shared_by_sanitized[skey] then
                        shared_by_sanitized[skey] = s
                    end
                end
            end
        end
    end
    plan.shared_songlist_count = #shared_list_order
    if plan.has_packlist and #plan.packs > 1 then
        plan.notes[#plan.notes + 1] = string.format("检测到聚合 packlist（包含 %d 个曲包定义），已自动映射关联曲目", #plan.packs)
    elseif plan.has_packlist and #plan.packs == 1 then
        plan.notes[#plan.notes + 1] = "检测到 packlist 曲包定义: " .. tostring(plan.packs[1].id)
    end
    if plan.shared_songlist_count > 1 then
        plan.notes[#plan.notes + 1] = string.format("检测到多曲目聚合 songlist（有效 %d 首），已按目录名自动匹配谱面资产", plan.shared_songlist_count)
    end
    if plan.deleted_skipped_count > 0 then
        plan.notes[#plan.notes + 1] = string.format("已自动过滤聚合 songlist 中 %d 首 deleted 曲目", plan.deleted_skipped_count)
    end
    if plan.duplicate_shared_id_count > 0 then
        plan.notes[#plan.notes + 1] = string.format("聚合 songlist 含 %d 条重复 song_id（以后出现条目为准）", plan.duplicate_shared_id_count)
    end

    local default_pack_for_bundle = (#plan.packs == 1) and plan.packs[1].id or default_pack_id

    -- 3. Process every discovered song folder
    local matched_shared = {}
    for _, sdir in ipairs(scan.song_dirs or {}) do
        utils.yield_checkpoint()
        local raw_meta = nil
        local folder_key = utils.lower_ascii(sdir.folder_name)
        local folder_no_dl = folder_key:gsub("^dl_", "")

        -- Priority A: local songlist inside this song directory
        if sdir.local_songlist and #(sdir.local_songlist.songs or {}) > 0 then
            raw_meta = sdir.local_songlist.songs[1]
            if sdir.local_songlist.note and sdir.local_songlist.mode ~= "failed" then
                plan.notes[#plan.notes + 1] = sdir.folder_name .. ": " .. sdir.local_songlist.note
            end
        end
        -- Priority B: shared songlist entry matching folder name, dl_<id> stripped name, or sanitized id
        if not raw_meta then
            local cand = shared_by_id[folder_key]
                or (folder_no_dl ~= folder_key and shared_by_id[folder_no_dl])
                or shared_by_sanitized[utils.sanitize_id(folder_key, "song")]
                or (folder_no_dl ~= folder_key and shared_by_sanitized[utils.sanitize_id(folder_no_dl, "song")])
            if cand then
                raw_meta = cand
                matched_shared[utils.lower_ascii(tostring(cand.id))] = true
            end
        end
        -- Priority C: single-song shared songlist when there's exactly 1 song dir
        if not raw_meta and #scan.song_dirs == 1 and #shared_list_order == 1 then
            raw_meta = shared_list_order[1]
            matched_shared[utils.lower_ascii(tostring(raw_meta.id))] = true
        end

        -- Match local BG files against songlist.bg / diff.bg BEFORE assigning jacket fallback!
        resolve_song_bg_and_jacket(sdir, raw_meta, available_bg_set, bg_probe_available)

        -- Read AFF headers/body for BPM & difficulty estimation (bounded inside infer_from_aff)
        local aff_hints = {}
        for rc = 0, 4 do
            local af = sdir.aff_files[rc]
            if af and reader.read_text then
                utils.yield_checkpoint()
                local txt = reader.read_text(sdir.dir, af)
                if type(txt) == "string" and txt ~= "" then
                    aff_hints[rc] = repair.infer_from_aff(txt)
                end
            end
        end

        -- When folder was named dl_<id> without songlist, strip dl_ from inferred folder_name too
        local clean_folder_name = sdir.folder_name
        if not raw_meta and folder_no_dl ~= folder_key and folder_no_dl ~= "" then
            clean_folder_name = sdir.folder_name:sub(4)
        end

        local eval = repair.repair_and_validate_song(raw_meta, sdir, {
            official_song_ids = official_song_ids,
            official_pack_ids = official_pack_ids,
            existing_custom_pack_ids = existing_custom_pack_ids,
            pack_id_remap = plan.pack_id_remap,
            default_pack_id = default_pack_for_bundle,
            folder_name = clean_folder_name,
            aff_hints = aff_hints,
            available_bg_set = available_bg_set,
            bg_probe_available = bg_probe_available,
        })
        eval.assets = sdir
        eval.extra_file_count = #(sdir.unknown_files or {})

        -- Ensure referenced pack is planned if songlist named a custom pack not yet in packlist or existing packs
        if eval.pack_id ~= default_pack_id
            and not seen_pack[eval.pack_id]
            and not existing_custom_pack_ids[eval.pack_id]
            and not official_pack_ids[eval.pack_id] then
            seen_pack[eval.pack_id] = true
            local auto_pack = repair.repair_pack_entry({
                id = eval.pack_id,
                name_localized = { en = eval.pack_id },
                section = default_section,
            }, { default_section = default_section, official_pack_ids = official_pack_ids })
            auto_pack.auto_created = true
            auto_pack.notes[#auto_pack.notes + 1] = "由 songlist.set 自动创建对应曲包（可在确认页改选现有曲包）"
            plan.packs[#plan.packs + 1] = auto_pack
        end

        if eval.ok_min_playable then
            plan.ready_songs[#plan.ready_songs + 1] = eval
        else
            eval.incomplete_reason = "missing_media"
            plan.incomplete_songs[#plan.incomplete_songs + 1] = eval
        end
    end

    -- 4. Detect orphaned songlist entries with missing folders (tagged separately for smart batch skip!)
    for _ in pairs(matched_shared) do
        plan.matched_shared_count = plan.matched_shared_count + 1
    end
    local unmatched_step = 0
    for _, s in ipairs(shared_list_order) do
        unmatched_step = unmatched_step + 1
        if unmatched_step % 16 == 0 then utils.yield_checkpoint() end
        local key = utils.lower_ascii(tostring(s.id or ""))
        if key ~= "" and not matched_shared[key] then
            plan.unmatched_shared_count = plan.unmatched_shared_count + 1
            local eval = repair.repair_and_validate_song(s, {}, {
                official_song_ids = official_song_ids,
                official_pack_ids = official_pack_ids,
                existing_custom_pack_ids = existing_custom_pack_ids,
                pack_id_remap = plan.pack_id_remap,
                default_pack_id = default_pack_for_bundle,
                folder_name = tostring(s.id),
                available_bg_set = available_bg_set,
                bg_probe_available = bg_probe_available,
            })
            eval.assets = { dir = scan.root_dir, folder_name = tostring(s.id), aff_files = {} }
            eval.incomplete_reason = "unmatched_shared"
            eval.extra_file_count = 0
            plan.incomplete_songs[#plan.incomplete_songs + 1] = eval
        end
    end
    if plan.unmatched_shared_count > 0 then
        plan.notes[#plan.notes + 1] = string.format(
            "聚合 songlist 中有 %d 首曲目未找到对应谱面目录（可在确认页一键跳过，其余 %d 首可直接导入）",
            plan.unmatched_shared_count, #plan.ready_songs)
    end

    return plan
end

return M
