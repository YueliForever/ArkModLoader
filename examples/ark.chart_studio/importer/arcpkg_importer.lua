-- =============================================================================
-- importer/arcpkg_importer.lua — Dedicated ArcCreate .arcpkg plan builder.
-- Delegates unpacking, ArcCreate AFF lowering, and Scenecontrol asset retention
-- to the ark.scenecontrol native extension (ark.scenecontrol.import_arcpkg_manifest),
-- then builds chart_studio's standard interactive preview/import plan without
-- going through generic scanner / songlist_repair heuristics.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local store = require("catalog.store")
local query = require("catalog.query")
local theme = require("core.theme")

local M = {}
local seq = 0

local function release_stage_abs_dirs(dirs)
    if type(dirs) ~= "table" or not (ark and ark.platform and ark.platform.release_import_stage) then return end
    for _, abs_dir in ipairs(dirs) do
        if type(abs_dir) == "string" and abs_dir ~= "" then
            pcall(ark.platform.release_import_stage, abs_dir)
        end
    end
end

function M.is_arcpkg_archive(path)
    if type(path) ~= "string" or path == "" then return false end
    if utils.ext_lower(path) == "arcpkg" then return true end
    if ark and ark.scenecontrol and ark.scenecontrol.is_arcpkg then
        local ok, res = pcall(ark.scenecontrol.is_arcpkg, path)
        if ok and res == true then return true end
    end
    return false
end

function M.is_ready()
    if not (ark and ark.scenecontrol and ark.scenecontrol.import_arcpkg_manifest) then return false end
    if ark.scenecontrol.is_ready then
        local ok, ready = pcall(ark.scenecontrol.is_ready)
        return ok and ready == true
    end
    return true
end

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

local function default_section_id()
    local sec = state.settings and state.settings.default_pack_section or "arcaea"
    if not theme.VALID_SECTIONS[sec] then sec = "arcaea" end
    return sec
end

-- Collapse repetitive compiler notices into a single concise line and deduplicate real warnings.
local function summarize_warnings(warnings)
    local out, seen = {}, {}
    local wide_cnt, zero_cnt, tg_cnt = 0, 0, 0
    for _, w in ipairs(warnings or {}) do
        if type(w) == "string" and w ~= "" then
            if w:find("arctap.width:", 1, true) == 1 then
                wide_cnt = wide_cnt + 1
            elseif w:find("timing.zero_beats:", 1, true) == 1 then
                zero_cnt = zero_cnt + 1
            elseif w:find("timinggroup.", 1, true) == 1 then
                tg_cnt = tg_cnt + 1
            elseif not seen[w] then
                seen[w] = true
                out[#out + 1] = w
            end
        end
    end
    local parts = {}
    if wide_cnt > 0 then parts[#parts + 1] = string.format("变宽天键由运行时还原宽度(%d组)", wide_cnt) end
    if zero_cnt > 0 then parts[#parts + 1] = string.format("0拍timing归一化(%d处)", zero_cnt) end
    if tg_cnt > 0 then parts[#parts + 1] = string.format("timinggroup自定义属性精简(%d项)", tg_cnt) end
    if #parts > 0 then
        out[#out + 1] = "常规转换摘要：" .. table.concat(parts, "，")
    end
    return out
end

function M.prepare_plan(M_pipe, zip_path, opts, on_ready, on_complete)
    opts = utils.shallow_copy(opts or {})
    if not zip_path or zip_path == "" then
        if on_ready then on_ready(nil, "压缩包路径为空") end
        if on_complete then on_complete({ failed = { "压缩包路径为空" } }) end
        return false
    end
    if not M.is_ready() then
        local msg = "ark.scenecontrol 扩展未启用或未就绪，无法导入 .arcpkg"
        state.notify(msg, 3.5)
        if on_ready then on_ready(nil, msg) end
        if on_complete then on_complete({ failed = { msg } }) end
        return false
    end

    state.runtime.import_busy = true
    state.runtime.import_status = "正在解析并转换 ArcCreate .arcpkg 曲包..."
    state.runtime.import_progress = 10

    local unpack_abs
    state.runtime.frame_queue:push(function()
        seq = seq + 1
        local pst = (ark.platform and ark.platform.status and ark.platform.status()) or {}
        local stage_root = pst.staging_root or ""
        if stage_root == "" then
            local data_dir = (ark.storage and ark.storage.data_dir and ark.storage.data_dir()) or ""
            stage_root = data_dir
        end
        unpack_abs = utils.join_path(stage_root, string.format("tmp_arcpkg_unzip_%d_%d", utils.now_ms(), seq))
        local out_dir = utils.join_path(unpack_abs, "out")
        opts.arcpkg_stage_dirs = { unpack_abs }

        local options_json = utils.json_encode({
            write_source_archive = false,
            level_identifiers = opts.level_identifiers,
        }) or "{}"

        local ok_call, raw = pcall(ark.scenecontrol.import_arcpkg_manifest, zip_path, out_dir, options_json)
        local manifest = (ok_call and type(raw) == "string") and utils.json_decode(raw) or nil
        if type(manifest) ~= "table" or manifest.ok ~= true then
            release_stage_abs_dirs(opts.arcpkg_stage_dirs)
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.runtime.import_progress = 0
            local msg = (type(manifest) == "table" and tostring(manifest.error or "")) or ""
            if msg == "" and type(manifest) == "table" and type(manifest.failures) == "table" and manifest.failures[1] then
                msg = tostring(manifest.failures[1].reason or "")
            end
            if msg == "" then
                msg = tostring(raw or "无法解析 arcpkg 导入结果")
            end
            state.notify("arcpkg 导入失败: " .. msg, 4.0)
            if on_ready then on_ready(nil, msg) end
            if on_complete then on_complete({ failed = { msg } }) end
            return
        end

        utils.yield_checkpoint()
        local official_packs, official_songs = collect_official_sets()

        local plan = {
            packs = {},
            ready_songs = {},
            incomplete_songs = {},
            nested_archives = {},
            notes = {},
            has_packlist = false,
            has_shared_songlist = false,
        }

        local lv_by_identifier = {}
        for _, lv in ipairs(manifest.levels or {}) do
            if type(lv) == "table" and type(lv.identifier) == "string" then
                lv_by_identifier[lv.identifier] = lv
            end
        end

        local level_planned_pack = {}
        for _, mp in ipairs(manifest.packs or {}) do
            local pid = utils.sanitize_id("arcpkg_" .. tostring(mp.identifier or mp.pack_name or "pack"), "pack")
            while official_packs[pid] do
                pid = pid .. "_pkg"
            end
            local already_exists = (state.data.packs and state.data.packs[pid] ~= nil)
            local name = tostring(mp.pack_name or mp.identifier or pid)
            local pack_obj = {
                id = pid,
                name_localized = { en = name, ["zh-Hans"] = name },
                description_localized = { en = "Imported from ArcCreate .arcpkg" },
                section = default_section_id(),
                plus_character = -1,
                custom_banner = true,
            }
            plan.packs[#plan.packs + 1] = {
                id = pid,
                pack_obj = pack_obj,
                cover_src = (type(mp.cover_path) == "string") and mp.cover_path or "",
                auto_created = not already_exists,
                notes = {},
            }
            local member_ids = mp.member_identifiers or {}
            for _, mid in ipairs(member_ids) do
                if lv_by_identifier[mid] then
                    level_planned_pack[mid] = pid
                end
            end
            if #(mp.member_identifiers or {}) > 0 or #(mp.member_song_ids or {}) > 0 then
                plan.has_packlist = true
            end
        end

        local fallback_pack = tostring(opts.target_pack_id or "")
        if fallback_pack == "" or official_packs[fallback_pack] then
            fallback_pack = store.DEFAULT_PACK_ID
        end

        for _, lv in ipairs(manifest.levels or {}) do
            utils.yield_checkpoint()
            local pack_id = level_planned_pack[lv.identifier] or fallback_pack
            local song_obj = type(lv.songlist) == "table" and utils.deep_copy(lv.songlist) or {}
            song_obj.id = tostring(lv.song_id or song_obj.id or "")
            song_obj.set = pack_id

            local aff_map = {}
            local audio_map, jacket_map, ir_stats_map = {}, {}, {}
            local first_audio, first_jacket = nil, nil
            local total_wide_arctaps = 0
            for _, d in ipairs(lv.difficulties or {}) do
                local rc = tonumber(d.rating_class)
                if rc and rc >= 0 and rc <= 4 then
                    rc = math.floor(rc)
                    local key = tostring(rc)
                    aff_map[key] = d.aff_file or (key .. ".aff")
                    if type(d.audio_file) == "string" and d.audio_file ~= "" then
                        audio_map[key] = d.audio_file
                        first_audio = first_audio or d.audio_file
                    end
                    if type(d.jacket_file) == "string" and d.jacket_file ~= "" then
                        jacket_map[key] = d.jacket_file
                        first_jacket = first_jacket or d.jacket_file
                    end
                    ir_stats_map[key] = {
                        note_count = tonumber(d.ir_note_count) or 0,
                        duration_ms = tonumber(d.ir_duration_ms) or 0,
                        wide_arctap_count = tonumber(d.ir_wide_arctap_count) or 0,
                        timing_group_count = tonumber(d.ir_timing_group_count) or 0,
                        provenance_file = type(d.provenance_file) == "string" and d.provenance_file or "",
                    }
                    total_wide_arctaps = total_wide_arctaps + ir_stats_map[key].wide_arctap_count
                end
            end

            local warnings = summarize_warnings(lv.warnings)
            if lv.has_compiled_scenecontrol then
                warnings[#warnings + 1] = "已附带预编译 Scenecontrol 图（.sc.json），游玩时优先加载"
            elseif lv.has_lua_scenecontrol then
                warnings[#warnings + 1] = "已附带 Scenecontrol Lua 脚本，游玩时按 IR 指纹编译缓存"
            end
            if total_wide_arctaps > 0 then
                warnings[#warnings + 1] = string.format("包含 %d 个变宽天键（由来源清单校验并在运行时还原）", total_wide_arctaps)
            end

            local ev = {
                song_id = song_obj.id,
                song_obj = song_obj,
                pack_id = pack_id,
                raw_set = pack_id,
                set_status = "existing",
                bg_status = "native_ok",
                warnings = warnings,
                assets = {
                    dir = lv.output_dir,
                    aff_files = aff_map,
                    audio_file = first_audio,
                    jacket_file = first_jacket,
                },
                arcpkg = {
                    identifier = lv.identifier,
                    source_dir = lv.output_dir,
                    difficulties = lv.difficulties or {},
                    audio_map = audio_map,
                    jacket_map = jacket_map,
                    ir_stats = ir_stats_map,
                },
            }
            plan.ready_songs[#plan.ready_songs + 1] = ev
        end

        for _, f in ipairs(manifest.failures or {}) do
            local note = string.format("未导入曲目 %s：%s", tostring(f.identifier or "?"), tostring(f.reason or "未知原因"))
            plan.notes[#plan.notes + 1] = note
        end

        if #plan.ready_songs == 0 then
            release_stage_abs_dirs(opts.arcpkg_stage_dirs)
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.runtime.import_progress = 0
            local msg = "arcpkg 内没有可成功导入的曲目"
            state.notify(msg, 3.5)
            if on_ready then on_ready(nil, msg) end
            if on_complete then on_complete({ failed = { msg } }) end
            return
        end

        M_pipe.analyze_plan_conflicts(plan, official_songs, {})
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0

        local pid = "plan_" .. tostring(utils.now_ms()) .. "_" .. tostring(seq)
        local src_label = opts.source_label or utils.basename(zip_path)
        local preview = M_pipe.build_preview_payload(pid, plan, src_label)
        state.runtime.pending_import_plan = {
            id = pid,
            plan = plan,
            opts = opts,
            source_label = src_label,
            preview = preview,
        }
        if opts.auto_commit_arcpkg then
            local ok_c, err_c = M_pipe.commit_pending_plan(pid, {}, on_complete)
            if not ok_c and on_complete then
                on_complete({ failed = { tostring(err_c or "导入提交失败") } })
            end
            return
        end
        if on_ready then on_ready(preview, nil) end
    end, "prepare_arcpkg", function(err)
        release_stage_abs_dirs(opts.arcpkg_stage_dirs)
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0
        if on_ready then on_ready(nil, "arcpkg 解析出错: " .. tostring(err)) end
        if on_complete then on_complete({ failed = { tostring(err) } }) end
    end)
    return true
end

return M
