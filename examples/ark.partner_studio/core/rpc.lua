-- =============================================================================
-- core/rpc.lua — Complete JSON-RPC Service for 搭档工坊 (ark.partner_studio)
--
-- Backed 100% by `ark.partners.*`, `ark.live_art.*`, `ark.storage.*`, and
-- `ark.platform.*`. Never executes user scripts or grants permissions itself;
-- all permission approvals route to `ark.mod_manager` via `request_manager_consent`.
-- =============================================================================

local base64 = require("core.base64")

local M = {}

local MOD_ID = "ark.partner_studio"

local VALID_SLOTS = {
    standing = "image/*",
    awakened = "image/*",
    icon = "image/*",
    cutin_image = "image/*",
    cutin_sfx = "audio/*",
    crop_source = "image/*",
    spine_model = "application/json",
    spine_atlas = "*/*",
    spine_texture = "image/*",
    spine_model_uncap = "application/json",
    spine_atlas_uncap = "*/*",
    spine_texture_uncap = "image/*",
}

local IMAGE_PREVIEW_SLOTS = {
    standing = true,
    awakened = true,
    icon = true,
    cutin_image = true,
    crop_source = true,
}

local function safe_decode_json(text, fallback)
    if type(text) ~= "string" or text == "" then
        return fallback
    end
    if ark and ark.json and ark.json.decode then
        local ok, val = pcall(ark.json.decode, text)
        if ok and val ~= nil then
            return val
        end
    end
    return fallback
end

local function safe_encode_json(val)
    if ark and ark.json and ark.json.encode then
        local ok, s = pcall(ark.json.encode, val)
        if ok and type(s) == "string" then
            return s
        end
    end
    return "{}"
end

local function normalize_path_sep(p)
    if type(p) ~= "string" then return "" end
    return (p:gsub("\\", "/"))
end

local function join_path(a, b)
    a = normalize_path_sep(a)
    b = normalize_path_sep(b)
    if a == "" then return b end
    if b == "" then return a end
    if a:sub(-1) == "/" then a = a:sub(1, -2) end
    if b:sub(1, 1) == "/" then b = b:sub(2) end
    return a .. "/" .. b
end

local function file_ext_lower(path)
    if type(path) ~= "string" then return "" end
    local ext = path:match("%.([%w]+)$")
    if not ext then return "" end
    return "." .. ext:lower()
end

local function sanitize_token(s)
    if type(s) ~= "string" then return "partner" end
    local cleaned = s:gsub("[^%w._-]", "_")
    if cleaned == "" then return "partner" end
    return cleaned
end

local function detect_lang()
    if ark and ark.i18n and ark.i18n.get_locale then
        local ok, loc = pcall(ark.i18n.get_locale)
        if ok and type(loc) == "string" and loc ~= "" then
            local lower = loc:lower()
            if lower:find("hant") or lower:find("tw") or lower:find("hk") then
                return "zh-Hant"
            elseif lower:find("zh") or lower:find("cn") then
                return "zh-Hans"
            end
            return "en"
        end
    end
    return "zh-Hans"
end

function M.get_theme()
    if ark and ark.storage and ark.storage.get then
        local v = ark.storage.get("ui_theme")
        if v == "light" or v == "dark" then return v end
    end
    if ark and ark.settings and ark.settings.get_option then
        local ok, opt = pcall(ark.settings.get_option, "theme_mode")
        if ok and tonumber(opt) == 1 then return "dark" end
    end
    return "light"
end

local function load_preview_manifest()
    if ark and ark.storage and ark.storage.get then
        local raw = ark.storage.get("preview_manifest_v1")
        local decoded = safe_decode_json(raw, nil)
        if type(decoded) == "table" then return decoded end
    end
    return {}
end

local function save_preview_manifest(manifest)
    if ark and ark.storage and ark.storage.set then
        ark.storage.set("preview_manifest_v1", safe_encode_json(manifest))
        if ark.storage.save then pcall(ark.storage.save) end
    end
end

local function record_preview_rel(partner_id, slot, rel_path)
    local manifest = load_preview_manifest()
    if type(manifest[partner_id]) ~= "table" then
        manifest[partner_id] = {}
    end
    manifest[partner_id][slot] = rel_path
    save_preview_manifest(manifest)
end

local function clear_preview_records(partner_id)
    local manifest = load_preview_manifest()
    if type(manifest[partner_id]) == "table" then
        if ark and ark.storage and ark.storage.delete_file then
            for _, rel in pairs(manifest[partner_id]) do
                if type(rel) == "string" and rel ~= "" then
                    pcall(ark.storage.delete_file, rel)
                end
            end
        end
        manifest[partner_id] = nil
        save_preview_manifest(manifest)
    end
end

local function stage_preview_copy(partner_id, slot, src_abs_path)
    if not IMAGE_PREVIEW_SLOTS[slot] then return nil end
    if not (ark and ark.storage and ark.storage.data_dir) then return nil end
    local data_dir = ark.storage.data_dir()
    if type(data_dir) ~= "string" or data_dir == "" then return nil end
    local ext = file_ext_lower(src_abs_path)
    if ext ~= ".png" and ext ~= ".jpg" and ext ~= ".jpeg" and ext ~= ".webp" then
        ext = ".png"
    end
    local rel = "previews/" .. sanitize_token(partner_id) .. "/" .. slot .. ext
    local dst_abs = join_path(data_dir, rel)
    -- Ensure parent directory exists via a zero-overhead placeholder write if needed
    if ark.storage.write_file then
        pcall(ark.storage.write_file, rel, "")
    end
    if ark.platform and ark.platform.copy_import_file then
        local ok_cp = pcall(ark.platform.copy_import_file, src_abs_path, dst_abs)
        if ok_cp then
            record_preview_rel(partner_id, slot, rel)
            return "../_data/" .. rel
        end
    end
    return nil
end

local function build_preview_urls(partner, catalog_active, manifest)
    local urls = {}
    local pid = partner.id or ""
    local nid = tonumber(partner.native_id) or 0
    local rev = tostring(partner.revision or 1)
    local local_map = (type(manifest) == "table" and type(manifest[pid]) == "table") and manifest[pid] or {}

    local function pick_url(slot, vfs_rel)
        local rel = local_map[slot]
        if type(rel) == "string" and rel ~= "" then
            return "../_data/" .. rel .. "?rev=" .. rev
        end
        if catalog_active and nid >= 150 and type(vfs_rel) == "string" and vfs_rel ~= "" then
            return "../_ark/vfs/" .. vfs_rel .. "?rev=" .. rev
        end
        return ""
    end

    local assets = type(partner.assets) == "table" and partner.assets or {}
    if type(assets.standing) == "string" and assets.standing ~= "" then
        urls.standing = pick_url("standing", "char/1080/" .. tostring(nid) .. ".png")
    else
        urls.standing = local_map.standing and ("../_data/" .. local_map.standing .. "?rev=" .. rev) or ""
    end
    if type(assets.awakened) == "string" and assets.awakened ~= "" then
        urls.awakened = pick_url("awakened", "char/1080/" .. tostring(nid) .. "u.png")
    else
        urls.awakened = local_map.awakened and ("../_data/" .. local_map.awakened .. "?rev=" .. rev) or ""
    end
    if type(assets.icon) == "string" and assets.icon ~= "" then
        urls.icon = pick_url("icon", "char/" .. tostring(nid) .. "_icon.png")
    else
        urls.icon = local_map.icon and ("../_data/" .. local_map.icon .. "?rev=" .. rev) or ""
    end
    if type(assets.cutin_image) == "string" and assets.cutin_image ~= "" then
        urls.cutin_image = pick_url("cutin_image", "")
    else
        urls.cutin_image = local_map.cutin_image and ("../_data/" .. local_map.cutin_image .. "?rev=" .. rev) or ""
    end
    if type(local_map.crop_source) == "string" and local_map.crop_source ~= "" then
        urls.crop_source = "../_data/" .. local_map.crop_source .. "?rev=" .. rev
    end
    return urls
end

local function is_auto_reload_enabled()
    if ark and ark.settings and ark.settings.get_option then
        local ok, v = pcall(ark.settings.get_option, "auto_reload_catalog")
        if ok and v ~= nil then
            if type(v) == "boolean" then return v end
            if type(v) == "number" then return v ~= 0 end
        end
    end
    return true
end

local function maybe_reload_catalog()
    if is_auto_reload_enabled() and ark and ark.partners and ark.partners.reload_native_catalog then
        pcall(ark.partners.reload_native_catalog)
    end
end

local function query_sandbox_and_network()
    local sb = "standard"
    if ark and ark.get_sandbox_mode then
        local ok, v = pcall(ark.get_sandbox_mode)
        if ok and type(v) == "string" and v ~= "" then sb = v end
    end
    local net_mode = "official"
    if ark and ark.manager and ark.manager.server_info then
        local ok, info = pcall(ark.manager.server_info)
        if ok and type(info) == "table" and type(info.mode) == "string" then
            net_mode = info.mode
        end
    end
    return sb, net_mode
end

local function collect_skills_with_status()
    local result = {}
    if not (ark and ark.partners and ark.partners.list_skills) then
        return result
    end
    local ok, raw = pcall(ark.partners.list_skills)
    if not ok or type(raw) ~= "table" then return result end

    local status_cache = {}
    for _, sk in ipairs(raw) do
        local owner = tostring(sk.owner_mod_id or "")
        local mod_st = nil
        if owner ~= "" then
            if status_cache[owner] == nil and ark.partners.get_skill_mod_status then
                local ok_s, st_json = pcall(ark.partners.get_skill_mod_status, owner)
                status_cache[owner] = ok_s and safe_decode_json(st_json, {}) or {}
            end
            mod_st = status_cache[owner]
        end
        local schema = safe_decode_json(sk.config_schema_json, nil)
        result[#result + 1] = {
            id = tostring(sk.id or ""),
            owner_mod_id = owner,
            name = tostring(sk.name or sk.id or ""),
            description = tostring(sk.description or ""),
            initial_hp = tonumber(sk.initial_hp) or 0,
            max_hp = tonumber(sk.max_hp) or 100,
            fail_on_zero = sk.fail_on_zero == true,
            requires_offline = sk.requires_offline ~= false,
            combo_milestone_step = tonumber(sk.combo_milestone_step) or 0,
            hp_threshold = tonumber(sk.hp_threshold) or 0,
            config_schema = schema,
            mod_status = mod_st,
        }
    end
    return result
end

function M.viewport()
    if ark and ark.ui and ark.ui.get_visible_rect then
        local ok, x, y, w, h = pcall(ark.ui.get_visible_rect)
        if ok and w and h and w > 1 and h > 1 then
            return { x = x, y = y, width = w, height = h }
        end
    end
    return { x = 0, y = 0, width = 1280, height = 720 }
end

function M.build_state(runtime_ctx)
    local sb, net_mode = query_sandbox_and_network()
    local toggles = {
        spine_enabled = true,
        interaction_enabled = true,
        voice_enabled = true,
        lip_sync_enabled = true,
        native_catalog_enabled = true,
    }
    if ark and ark.partners and ark.partners.get_global_toggles then
        local ok_t, t = pcall(ark.partners.get_global_toggles)
        if ok_t and type(t) == "table" then toggles = t end
    end

    local injection_allowed = (toggles.native_catalog_enabled == true)
        and (sb == "offline" or net_mode == "offline" or net_mode == "community")

    local partners = {}
    if ark and ark.partners and ark.partners.list_partners_json then
        local ok_l, raw_json = pcall(ark.partners.list_partners_json)
        if ok_l and type(raw_json) == "string" then
            local decoded = safe_decode_json(raw_json, {})
            if type(decoded) == "table" then
                partners = decoded
            end
        end
    end

    local manifest = load_preview_manifest()
    local mod_status_cache = {}
    for _, p in ipairs(partners) do
        p.preview_urls = build_preview_urls(p, injection_allowed, manifest)
        if type(p.skill_bindings) == "table" then
            for _, b in ipairs(p.skill_bindings) do
                local mid = tostring(b.mod_id or "")
                if mid ~= "" and ark and ark.partners and ark.partners.get_skill_mod_status then
                    if mod_status_cache[mid] == nil then
                        local ok_s, st_json = pcall(ark.partners.get_skill_mod_status, mid)
                        mod_status_cache[mid] = ok_s and safe_decode_json(st_json, {}) or {}
                    end
                    b.mod_status = mod_status_cache[mid]
                end
            end
        end
    end

    local selected_id = ""
    if ark and ark.partners and ark.partners.get_selected_custom then
        local ok_sel, sid = pcall(ark.partners.get_selected_custom)
        if ok_sel and type(sid) == "string" then selected_id = sid end
    end

    local partner_status = {}
    if ark and ark.partners and ark.partners.status then
        local ok_ps, ps = pcall(ark.partners.status)
        if ok_ps and type(ps) == "table" then partner_status = ps end
    end

    local spine_ready = false
    local live_art_status = {}
    if ark and ark.live_art then
        if ark.live_art.is_spine_ready then
            local ok_sr, sr = pcall(ark.live_art.is_spine_ready)
            if ok_sr then spine_ready = sr == true end
        end
        if ark.live_art.status then
            local ok_ls, ls = pcall(ark.live_art.status)
            if ok_ls and type(ls) == "table" then live_art_status = ls end
        end
    end

    local ctx = type(runtime_ctx) == "table" and runtime_ctx or {}
    return {
        version = (ark and ark.get_version and ark.get_version()) or "dev",
        lang = detect_lang(),
        theme = M.get_theme(),
        sandbox_mode = sb,
        network_mode = net_mode,
        injection_allowed = injection_allowed,
        spine_ready = spine_ready,
        partner_status = partner_status,
        live_art_status = live_art_status,
        toggles = toggles,
        partners = partners,
        selected_partner_id = selected_id,
        skills = collect_skills_with_status(),
        active_scene = tostring(ctx.active_scene or "MainMenuScene"),
        viewport = M.viewport(),
        drag_mode = ctx.drag_mode == true,
        drag_partner_id = tostring(ctx.drag_partner_id or ""),
        drag_scene_key = tostring(ctx.drag_scene_key or "default"),
    }
end

local function fetch_partner_enriched(partner_id)
    if not (ark and ark.partners and ark.partners.get_partner_json) then return nil end
    local raw = ark.partners.get_partner_json(partner_id)
    if type(raw) ~= "string" then return nil end
    local p = safe_decode_json(raw, nil)
    if type(p) ~= "table" then return nil end
    local sb, net_mode = query_sandbox_and_network()
    local toggles = (ark.partners.get_global_toggles and ark.partners.get_global_toggles()) or {}
    local active = (toggles.native_catalog_enabled == true)
        and (sb == "offline" or net_mode == "offline" or net_mode == "community")
    p.preview_urls = build_preview_urls(p, active, load_preview_manifest())
    return p
end

local function mime_for_slot(slot)
    if VALID_SLOTS[slot] then return VALID_SLOTS[slot] end
    if type(slot) == "string" and slot:sub(1, 6) == "voice:" then
        return "audio/*"
    end
    return "*/*"
end

--- Dispatch a WebView / test RPC call.
--- Returns `(result_table, nil)` on sync success, `(nil, err_string)` on sync failure,
--- or `(nil, nil)` when an async callback will invoke `reply(ok, payload)`.
function M.handle(method, payload, reply, hooks)
    payload = type(payload) == "table" and payload or {}
    hooks = type(hooks) == "table" and hooks or {}

    if not (ark and ark.partners) then
        return nil, "ark.partners extension is not loaded"
    end

    if method == "get_state" then
        return M.build_state(hooks.runtime_ctx)
    elseif method == "get_viewport" then
        return M.viewport()

    elseif method == "set_theme" then
        local theme = (payload.theme == "dark") and "dark" or "light"
        if ark.storage and ark.storage.set then
            ark.storage.set("ui_theme", theme)
            if ark.storage.save then pcall(ark.storage.save) end
        end
        return { ok = true, theme = theme }

    elseif method == "create_partner" then
        local spec = type(payload.partner) == "table" and payload.partner or payload
        local spec_json = type(payload.partner_json) == "string" and payload.partner_json or safe_encode_json(spec)
        local pid, nid_or_err = ark.partners.create_partner_json(spec_json)
        if not pid then
            return nil, tostring(nid_or_err or "create_partner failed")
        end
        maybe_reload_catalog()
        return {
            ok = true,
            id = pid,
            native_id = nid_or_err,
            partner = fetch_partner_enriched(pid),
        }

    elseif method == "update_partner" then
        local pid = tostring(payload.partner_id or payload.id or "")
        if pid == "" then return nil, "missing partner_id" end
        local patch = type(payload.patch) == "table" and payload.patch or payload
        local patch_json = type(payload.patch_json) == "string" and payload.patch_json or safe_encode_json(patch)
        local ok, err = ark.partners.update_partner_json(pid, patch_json)
        if not ok then return nil, tostring(err or "update_partner failed") end
        maybe_reload_catalog()
        return {
            ok = true,
            id = pid,
            partner = fetch_partner_enriched(pid),
        }

    elseif method == "delete_partner" then
        local pid = tostring(payload.partner_id or payload.id or "")
        if pid == "" then return nil, "missing partner_id" end
        local ok, err = ark.partners.delete_partner(pid)
        if not ok then return nil, tostring(err or "delete_partner failed") end
        clear_preview_records(pid)
        maybe_reload_catalog()
        return { ok = true, id = pid }

    elseif method == "duplicate_partner" then
        local src_id = tostring(payload.partner_id or payload.id or "")
        if src_id == "" then return nil, "missing partner_id" end
        local new_name = type(payload.new_name) == "string" and payload.new_name or nil
        local new_id, nid_or_err = ark.partners.duplicate_partner(src_id, new_name)
        if not new_id then return nil, tostring(nid_or_err or "duplicate_partner failed") end
        maybe_reload_catalog()
        return {
            ok = true,
            id = new_id,
            native_id = nid_or_err,
            partner = fetch_partner_enriched(new_id),
        }

    elseif method == "select_partner" then
        local pid = payload.partner_id
        if pid == "" or pid == false then pid = nil end
        local ok = ark.partners.select_custom(pid)
        if not ok then return nil, "failed to select custom partner" end
        local cur = (ark.partners.get_selected_custom and ark.partners.get_selected_custom()) or ""
        return { ok = true, selected_partner_id = cur }

    elseif method == "set_partner_asset_path" then
        local pid = tostring(payload.partner_id or "")
        local slot = tostring(payload.slot or "")
        local src_path = tostring(payload.src_path or "")
        if pid == "" or slot == "" or src_path == "" then
            return nil, "partner_id, slot, and src_path are required"
        end
        if slot == "crop_source" then
            local url = stage_preview_copy(pid, "crop_source", src_path)
            if not url then return nil, "failed to stage crop source preview" end
            return { ok = true, preview_url = url }
        end
        local rel, err = ark.partners.set_partner_asset(pid, slot, src_path)
        if not rel then return nil, tostring(err or "set_partner_asset failed") end
        local preview_url = stage_preview_copy(pid, slot, src_path)
        maybe_reload_catalog()
        return {
            ok = true,
            rel_path = rel,
            preview_url = preview_url or "",
            partner = fetch_partner_enriched(pid),
        }

    elseif method == "pick_and_set_asset" then
        local pid = tostring(payload.partner_id or "")
        local slot = tostring(payload.slot or "")
        if pid == "" or slot == "" then return nil, "partner_id and slot are required" end
        if not (ark.platform and ark.platform.pick_file) then
            return nil, "OS file picker unavailable on this platform"
        end
        local mime = mime_for_slot(slot)
        local req_id, perr = ark.platform.pick_file(mime, function(ok_pick, staged_path, err_str)
            if not ok_pick or type(staged_path) ~= "string" or staged_path == "" then
                if type(reply) == "function" then
                    reply(false, tostring(err_str ~= "" and err_str or "cancelled"))
                end
                return
            end
            if slot == "crop_source" then
                local url = stage_preview_copy(pid, "crop_source", staged_path)
                if type(reply) == "function" then
                    if url then
                        reply(true, { ok = true, preview_url = url })
                    else
                        reply(false, "failed to stage crop source preview")
                    end
                end
                return
            end
            local rel, serr = ark.partners.set_partner_asset(pid, slot, staged_path)
            if not rel then
                if type(reply) == "function" then
                    reply(false, tostring(serr or "set_partner_asset failed"))
                end
                return
            end
            local preview_url = stage_preview_copy(pid, slot, staged_path)
            maybe_reload_catalog()
            if type(reply) == "function" then
                reply(true, {
                    ok = true,
                    rel_path = rel,
                    preview_url = preview_url or "",
                    partner = fetch_partner_enriched(pid),
                })
            end
            if type(hooks.notify_refresh) == "function" then hooks.notify_refresh() end
        end)
        if not req_id then
            return nil, tostring(perr or "failed to open file picker")
        end
        return nil, nil -- async reply

    elseif method == "save_cropped_icon" then
        local pid = tostring(payload.partner_id or "")
        local png_b64 = tostring(payload.png_base64 or "")
        if pid == "" or png_b64 == "" then
            return nil, "partner_id and png_base64 are required"
        end
        local png_bytes, derr = base64.decode(png_b64)
        if not png_bytes then
            return nil, tostring(derr or "invalid base64 PNG")
        end
        -- Strictly verify PNG magic header (\137PNG\r\n\26\n)
        if #png_bytes < 45 or png_bytes:sub(1, 8) ~= "\137PNG\r\n\26\n" or
            png_bytes:sub(13, 16) ~= "IHDR" or png_bytes:sub(-8, -5) ~= "IEND" then
            return nil, "cropped icon must be a valid PNG image"
        end
        if not (ark.storage and ark.storage.write_file and ark.storage.data_dir) then
            return nil, "mod file storage unavailable"
        end
        local rel = "previews/" .. sanitize_token(pid) .. "/icon.png"
        local wok, werr = ark.storage.write_file(rel, png_bytes)
        if not wok then
            return nil, tostring(werr or "failed to write cropped icon PNG")
        end
        local dir, dir_err = ark.storage.data_dir()
        if not dir or dir == "" then return nil, tostring(dir_err or "storage directory unavailable") end
        local abs_path = join_path(dir, rel)
        local asset_rel, aerr = ark.partners.set_partner_asset(pid, "icon", abs_path)
        if not asset_rel then
            return nil, tostring(aerr or "failed to import cropped icon asset")
        end
        record_preview_rel(pid, "icon", rel)
        if type(payload.crop) == "table" then
            local crop_patch = safe_encode_json({
                assets = {
                    icon_crop = {
                        source = tostring(payload.crop.source or "standing"),
                        cx = tonumber(payload.crop.cx) or 0.5,
                        cy = tonumber(payload.crop.cy) or 0.5,
                        scale = tonumber(payload.crop.scale) or 1.0,
                    },
                },
            })
            local updated, update_err = ark.partners.update_partner_json(pid, crop_patch)
            if not updated then return nil, tostring(update_err or "failed to save crop settings") end
        end
        local enriched = fetch_partner_enriched(pid)
        return {
            ok = true,
            rel_path = asset_rel,
            preview_url = (enriched and enriched.preview_urls and enriched.preview_urls.icon) or ("../_data/" .. rel),
            partner = enriched,
        }

    elseif method == "set_transform" then
        local pid = tostring(payload.partner_id or "")
        local scene_key = tostring(payload.scene_key or "default")
        if pid == "" then return nil, "missing partner_id" end
        local tf = {
            offset_x = tonumber(payload.offset_x or payload.x) or 0.0,
            offset_y = tonumber(payload.offset_y or payload.y) or 0.0,
            scale = tonumber(payload.scale) or 1.0,
            rotation = tonumber(payload.rotation) or 0.0,
        }
        local ok = ark.partners.set_partner_transform(pid, scene_key, tf)
        if not ok then return nil, "set_partner_transform failed" end
        -- When saving "default" (global transform) from the Studio UI, propagate to concrete scenes
        -- if requested (or by default when apply_all ~= false) so stale per-scene overrides never
        -- shadow the newly saved global transform.
        if scene_key == "default" and payload.apply_all ~= false then
            for _, sk in ipairs({ "main_menu", "partner_select", "result" }) do
                ark.partners.set_partner_transform(pid, sk, tf)
            end
        end
        return { ok = true, transform = tf, partner = fetch_partner_enriched(pid) }

    elseif method == "preview_transform" then
        local pid = tostring(payload.partner_id or "")
        local scene_key = tostring(payload.scene_key or "default")
        if pid == "" then return nil, "missing partner_id" end
        local tf = {
            offset_x = tonumber(payload.offset_x or payload.x) or 0.0,
            offset_y = tonumber(payload.offset_y or payload.y) or 0.0,
            scale = tonumber(payload.scale) or 1.0,
            rotation = tonumber(payload.rotation) or 0.0,
        }
        local ok = ark.partners.preview_partner_transform(pid, scene_key, tf)
        return { ok = ok == true, transform = tf }

    elseif method == "reset_transform" then
        local pid = tostring(payload.partner_id or "")
        local scene_key = tostring(payload.scene_key or "default")
        if pid == "" then return nil, "missing partner_id" end
        local tf = { offset_x = 0.0, offset_y = 0.0, scale = 1.0, rotation = 0.0 }
        local ok = ark.partners.set_partner_transform(pid, scene_key, tf)
        if not ok then return nil, "reset_transform failed" end
        if scene_key == "default" and payload.apply_all ~= false then
            for _, sk in ipairs({ "main_menu", "partner_select", "result" }) do
                ark.partners.set_partner_transform(pid, sk, tf)
            end
        end
        return { ok = true, transform = tf, partner = fetch_partner_enriched(pid) }

    elseif method == "enter_native_drag_mode" then
        local pid = tostring(payload.partner_id or "")
        local scene_key = tostring(payload.scene_key or "")
        if pid == "" then return nil, "missing partner_id" end
        if type(hooks.enter_drag_mode) == "function" then
            local ok, err = hooks.enter_drag_mode(pid, scene_key)
            if not ok then return nil, tostring(err or "failed to enter drag mode") end
            local resolved_key = (hooks.runtime_ctx and hooks.runtime_ctx.drag_scene_key) or scene_key
            return { ok = true, drag_mode = true, partner_id = pid, scene_key = resolved_key }
        end
        if scene_key == "" then scene_key = "default" end
        local ok = ark.partners.begin_drag_calibration(pid, scene_key)
        if not ok then return nil, "begin_drag_calibration failed" end
        return { ok = true, drag_mode = true, partner_id = pid, scene_key = scene_key }

    elseif method == "exit_native_drag_mode" then
        local commit = payload.commit ~= false
        if type(hooks.exit_drag_mode) == "function" then
            local ok, err = hooks.exit_drag_mode(commit)
            if not ok then return nil, tostring(err or "failed to exit drag mode") end
            return { ok = true, committed = commit }
        end
        local ok = ark.partners.end_drag_calibration(commit)
        return { ok = ok == true, committed = commit }

    elseif method == "set_global_toggles" then
        local ok = ark.partners.set_global_toggles(payload)
        if not ok then return nil, "set_global_toggles failed" end
        return {
            ok = true,
            toggles = ark.partners.get_global_toggles(),
        }

    elseif method == "reload_native_catalog" then
        local ok = ark.partners.reload_native_catalog()
        return { ok = ok == true }

    elseif method == "test_interaction" then
        local pid = payload.partner_id ~= "" and payload.partner_id or nil
        local zone = payload.zone_id ~= "" and payload.zone_id or nil
        local scene = payload.scene_name ~= "" and payload.scene_name or nil
        local ok = ark.partners.trigger_interaction(pid, zone, scene)
        return { ok = ok == true }

    elseif method == "test_voice" then
        local pid = payload.partner_id ~= "" and payload.partner_id or nil
        local group = tostring(payload.voice_group or "tap")
        local ok = ark.partners.play_voice(pid, group)
        return { ok = ok == true }

    elseif method == "stop_voice" then
        ark.partners.stop_voice()
        return { ok = true }

    elseif method == "set_skill_binding" then
        local pid = tostring(payload.partner_id or "")
        local mid = type(payload.mod_id) == "string" and payload.mod_id or nil
        local sid = tostring(payload.skill_id or "")
        local enabled = payload.enabled ~= false
        if pid == "" or sid == "" then return nil, "partner_id and skill_id are required" end
        local cfg_json = nil
        if type(payload.config_json) == "string" then
            cfg_json = payload.config_json
        elseif type(payload.config) == "table" then
            cfg_json = safe_encode_json(payload.config)
        end
        local ok, err = ark.partners.set_partner_skill_binding(pid, mid, sid, enabled, cfg_json)
        if not ok then return nil, tostring(err or "set_partner_skill_binding failed") end
        return { ok = true, partner = fetch_partner_enriched(pid) }

    elseif method == "get_skill_mod_status" then
        local mid = tostring(payload.mod_id or "")
        if mid == "" then return nil, "missing mod_id" end
        local raw = ark.partners.get_skill_mod_status(mid)
        return safe_decode_json(raw, { mod_id = mid, installed = false })

    elseif method == "request_manager_consent" then
        local mid = tostring(payload.mod_id or "")
        if mid == "" then return nil, "missing mod_id" end
        local ok = ark.partners.request_manager_consent(mid)
        local dispatched = false
        if ark.dispatch and ark.dispatch.call then
            local ok_call, res = pcall(ark.dispatch.call, "ark.mod_manager:open_mod_detail", { mod_id = mid })
            if ok_call and type(res) == "table" and res.ok == true then
                dispatched = true
            end
        end
        if payload.close_studio == true and type(hooks.close_studio) == "function" then
            hooks.close_studio("open_manager_consent")
        end
        return { ok = ok == true, dispatched = dispatched, mod_id = mid }

    elseif method == "export_partner" then
        local pid = tostring(payload.partner_id or "")
        if pid == "" then return nil, "missing partner_id" end
        if not (ark.storage and ark.storage.data_dir) then
            return nil, "mod file storage unavailable"
        end
        local data_dir = ark.storage.data_dir()
        local rel = "exports/" .. sanitize_token(pid) .. ".arkpartner.zip"
        if ark.storage.write_file then
            pcall(ark.storage.write_file, rel, "")
        end
        local dst_zip = join_path(data_dir, rel)
        local report_json, err = ark.partners.export_partner_archive(pid, dst_zip)
        if not report_json then
            return nil, tostring(err or "export_partner_archive failed")
        end
        local report = safe_decode_json(report_json, {})

        local plat_st = (ark.platform and ark.platform.status) and ark.platform.status() or nil
        local want_os_export = (payload.prompt_os_export ~= false)
            and plat_st and plat_st.jni_bridge_available
            and ark.platform and ark.platform.export_file_to_directory
            and type(reply) == "function"

        if want_os_export then
            local suggested = sanitize_token(pid) .. ".arkpartner.zip"
            local req_id = ark.platform.export_file_to_directory(dst_zip, suggested, "application/zip",
                function(ok_exp, out_path, eerr)
                    if ok_exp then
                        reply(true, {
                            ok = true,
                            exported_path = out_path ~= "" and out_path or dst_zip,
                            local_path = dst_zip,
                            report = report,
                        })
                    else
                        reply(true, {
                            ok = true,
                            os_export_cancelled = true,
                            os_export_error = tostring(eerr or ""),
                            local_path = dst_zip,
                            report = report,
                        })
                    end
                end)
            if req_id then
                return nil, nil -- async reply
            end
        end

        return {
            ok = true,
            local_path = dst_zip,
            report = report,
        }

    elseif method == "import_partner_path" then
        local src_zip = tostring(payload.src_path or "")
        local policy = tostring(payload.conflict_policy or "rename")
        if src_zip == "" then return nil, "missing src_path" end
        local report_json, err = ark.partners.import_partner_archive(src_zip, policy)
        if not report_json then
            return nil, tostring(err or "import_partner_archive failed")
        end
        maybe_reload_catalog()
        return {
            ok = true,
            report = safe_decode_json(report_json, {}),
        }

    elseif method == "import_partner" then
        local policy = tostring(payload.conflict_policy or "rename")
        if not (ark.platform and ark.platform.pick_file) then
            return nil, "OS file picker unavailable on this platform"
        end
        local req_id, perr = ark.platform.pick_file("application/zip", function(ok_pick, staged_path, err_str)
            if not ok_pick or type(staged_path) ~= "string" or staged_path == "" then
                if type(reply) == "function" then
                    reply(false, tostring(err_str ~= "" and err_str or "cancelled"))
                end
                return
            end
            local report_json, ierr = ark.partners.import_partner_archive(staged_path, policy)
            if not report_json then
                if type(reply) == "function" then
                    reply(false, tostring(ierr or "import_partner_archive failed"))
                end
                return
            end
            maybe_reload_catalog()
            if type(reply) == "function" then
                reply(true, {
                    ok = true,
                    report = safe_decode_json(report_json, {}),
                })
            end
            if type(hooks.notify_refresh) == "function" then hooks.notify_refresh() end
        end)
        if not req_id then
            return nil, tostring(perr or "failed to open archive picker")
        end
        return nil, nil -- async reply
    end

    return nil, "unknown method: " .. tostring(method)
end

return M
