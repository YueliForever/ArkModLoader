-- =============================================================================
-- importer/songlist_repair.lua — High-compatibility tolerant JSON parser,
-- pure-Lua sandbox-safe structural salvager (zero regex watchdog triggers),
-- Arcaea 7.x packlist section fixer, BG availability reconciliation, AFF
-- metadata inferrer & minimum playable validator.
-- =============================================================================

local utils = require("core.utils")
local theme = require("core.theme")

local M = {}

local SECTION_ALIASES = {
    arcaea = "arcaea",
    free = "arcaea",
    custom = "arcaea",
    fanmade = "arcaea",
    default = "arcaea",
    base = "arcaea",
    mainstory = "mainstory",
    main = "mainstory",
    story = "mainstory",
    mainstory2 = "mainstory2",
    main2 = "mainstory2",
    story2 = "mainstory2",
    sidestory = "sidestory",
    side = "sidestory",
    collab = "collab",
    collaboration = "collab",
    variety = "variety",
    extend = "variety",
    memory = "variety",
    single = "variety",
    archive = "variety",
}

local function is_ws_byte(b)
    return b == 32 or b == 9 or b == 13 or b == 10
end

-- Pure-Lua byte-indexed cleaner: strips UTF-8 BOM, // and /* */ comments, and
-- trailing commas before } or ] while strictly respecting quoted strings.
-- Avoids wildcard gsub so large aggregated songlists never hit bounded_pattern_call
-- or the 500k Lua instruction watchdog on 3.2.0-beta.
function M.clean_json_text(raw)
    if type(raw) ~= "string" then return "" end
    local s = raw
    if s:sub(1, 3) == "\239\187\191" then
        s = s:sub(4)
    end
    local n = #s
    if n == 0 then return "" end

    -- Pass 1: strip comments while copying chunks between delimiters
    local p1 = {}
    local p1_n = 0
    local i = 1
    local seg_start = 1
    local in_str = false
    local esc = false
    local steps = 0

    while i <= n do
        steps = steps + 1
        if steps % 1024 == 0 then utils.yield_checkpoint() end
        local b = s:byte(i)
        if in_str then
            if esc then
                esc = false
            elseif b == 92 then -- '\'
                esc = true
            elseif b == 34 then -- '"'
                in_str = false
            end
            i = i + 1
        elseif b == 34 then -- '"'
            in_str = true
            i = i + 1
        elseif b == 47 and i < n then -- '/'
            local nb = s:byte(i + 1)
            if nb == 47 then -- '//'
                if i > seg_start then
                    p1_n = p1_n + 1
                    p1[p1_n] = s:sub(seg_start, i - 1)
                end
                i = i + 2
                while i <= n and s:byte(i) ~= 10 do
                    i = i + 1
                end
                seg_start = i
            elseif nb == 42 then -- '/*'
                if i > seg_start then
                    p1_n = p1_n + 1
                    p1[p1_n] = s:sub(seg_start, i - 1)
                end
                i = i + 2
                while i < n and not (s:byte(i) == 42 and s:byte(i + 1) == 47) do
                    i = i + 1
                end
                i = i + 2
                seg_start = i
            else
                i = i + 1
            end
        else
            i = i + 1
        end
    end
    if seg_start <= n then
        p1_n = p1_n + 1
        p1[p1_n] = s:sub(seg_start, n)
    end
    local no_comments = (p1_n == 1) and p1[1] or table.concat(p1)

    -- Pass 2: strip trailing commas before '}' (125) or ']' (93) outside strings
    local m = #no_comments
    local p2 = {}
    local p2_n = 0
    i = 1
    seg_start = 1
    in_str = false
    esc = false
    steps = 0

    while i <= m do
        steps = steps + 1
        if steps % 1024 == 0 then utils.yield_checkpoint() end
        local b = no_comments:byte(i)
        if in_str then
            if esc then
                esc = false
            elseif b == 92 then
                esc = true
            elseif b == 34 then
                in_str = false
            end
            i = i + 1
        elseif b == 34 then
            in_str = true
            i = i + 1
        elseif b == 44 then -- ','
            local j = i + 1
            while j <= m and is_ws_byte(no_comments:byte(j)) do
                j = j + 1
            end
            local next_b = (j <= m) and no_comments:byte(j) or 0
            if next_b == 125 or next_b == 93 then
                if i > seg_start then
                    p2_n = p2_n + 1
                    p2[p2_n] = no_comments:sub(seg_start, i - 1)
                end
                i = i + 1
                seg_start = i
            else
                i = i + 1
            end
        else
            i = i + 1
        end
    end
    if seg_start <= m then
        p2_n = p2_n + 1
        p2[p2_n] = no_comments:sub(seg_start, m)
    end
    local cleaned = (p2_n == 1) and p2[1] or table.concat(p2)

    -- Byte-level trim (avoids pattern matching on giant strings)
    local a, z = 1, #cleaned
    while a <= z and is_ws_byte(cleaned:byte(a)) do a = a + 1 end
    while z >= a and is_ws_byte(cleaned:byte(z)) do z = z - 1 end
    if a > z then return "" end
    if a > 1 or z < #cleaned then
        return cleaned:sub(a, z)
    end
    return cleaned
end

-- Unescape a JSON string slice (handles \", \\, \/, \n, \r, \t)
local function unescape_json_str(raw)
    if not raw or not raw:find("\\", 1, true) then return raw end
    local out = {}
    local i, n = 1, #raw
    while i <= n do
        local ch = raw:sub(i, i)
        if ch == "\\" and i < n then
            local nxt = raw:sub(i + 1, i + 1)
            if nxt == '"' or nxt == "\\" or nxt == "/" then
                out[#out + 1] = nxt
            elseif nxt == "n" then
                out[#out + 1] = "\n"
            elseif nxt == "r" then
                out[#out + 1] = "\r"
            elseif nxt == "t" then
                out[#out + 1] = "\t"
            else
                out[#out + 1] = nxt
            end
            i = i + 2
        else
            out[#out + 1] = ch
            i = i + 1
        end
    end
    return table.concat(out)
end

-- Extract a JSON string field value respecting escaped quotes (\")
local function find_json_string_field(src, key)
    local needle = '"' .. key .. '"'
    local n = #src
    local pos = 1
    while pos <= n do
        local f = src:find(needle, pos, true)
        if not f then return nil end
        local j = f + #needle
        while j <= n and is_ws_byte(src:byte(j)) do j = j + 1 end
        if j <= n and src:byte(j) == 58 then -- ':'
            j = j + 1
            while j <= n and is_ws_byte(src:byte(j)) do j = j + 1 end
            if j <= n and src:byte(j) == 34 then -- '"'
                local k = j + 1
                local esc = false
                while k <= n do
                    local b = src:byte(k)
                    if esc then
                        esc = false
                    elseif b == 92 then
                        esc = true
                    elseif b == 34 then
                        return unescape_json_str(src:sub(j + 1, k - 1))
                    elseif b == 10 or b == 13 then
                        break
                    end
                    k = k + 1
                end
            end
        end
        pos = f + #needle
    end
    return nil
end

-- Extract a balanced {...} or [...] slice starting at open_pos (string-aware)
local function slice_balanced(src, open_pos, open_b, close_b)
    local n = #src
    if open_pos < 1 or open_pos > n or src:byte(open_pos) ~= open_b then return nil, open_pos end
    local depth = 0
    local in_str = false
    local esc = false
    for i = open_pos, n do
        local b = src:byte(i)
        if in_str then
            if esc then
                esc = false
            elseif b == 92 then
                esc = true
            elseif b == 34 then
                in_str = false
            end
        elseif b == 34 then
            in_str = true
        elseif b == open_b then
            depth = depth + 1
        elseif b == close_b then
            depth = depth - 1
            if depth == 0 then
                return src:sub(open_pos, i), i
            end
        end
    end
    return src:sub(open_pos), n
end

-- Find a named JSON object or array block: "key" : { ... } or "key" : [ ... ]
local function find_named_block(src, key, open_b, close_b)
    local needle = '"' .. key .. '"'
    local n = #src
    local pos = 1
    while pos <= n do
        local f = src:find(needle, pos, true)
        if not f then return nil, nil, nil end
        local j = f + #needle
        while j <= n and is_ws_byte(src:byte(j)) do j = j + 1 end
        if j <= n and src:byte(j) == 58 then -- ':'
            j = j + 1
            while j <= n and is_ws_byte(src:byte(j)) do j = j + 1 end
            if j <= n and src:byte(j) == open_b then
                local blk, end_pos = slice_balanced(src, j, open_b, close_b)
                return blk, f, end_pos
            end
        end
        pos = f + #needle
    end
    return nil, nil, nil
end

-- Parse all key:"value" pairs inside a localized map block
local function parse_localized_block(block)
    if type(block) ~= "string" or block == "" then return nil end
    local decoded = utils.json_decode(block)
    if type(decoded) == "table" then return decoded end
    local loc = {}
    local i, n = 1, #block
    while i <= n do
        local q1 = block:find('"', i, true)
        if not q1 then break end
        local q2 = block:find('"', q1 + 1, true)
        if not q2 then break end
        local k = block:sub(q1 + 1, q2 - 1)
        local j = q2 + 1
        while j <= n and is_ws_byte(block:byte(j)) do j = j + 1 end
        if j <= n and block:byte(j) == 58 then
            j = j + 1
            while j <= n and is_ws_byte(block:byte(j)) do j = j + 1 end
            if j <= n and block:byte(j) == 34 then
                local v_end = j + 1
                local esc = false
                while v_end <= n do
                    local b = block:byte(v_end)
                    if esc then esc = false
                    elseif b == 92 then esc = true
                    elseif b == 34 then break end
                    v_end = v_end + 1
                end
                if v_end <= n and block:byte(v_end) == 34 then
                    loc[k] = unescape_json_str(block:sub(j + 1, v_end - 1))
                    i = v_end + 1
                else
                    i = q2 + 1
                end
            else
                i = q2 + 1
            end
        else
            i = q2 + 1
        end
    end
    return next(loc) and loc or nil
end

-- Salvage key-value pairs from a single broken JSON song/pack object.
-- Strips nested "difficulties": [...] first so difficulty overrides never bleed into top-level fields!
local function salvage_kv_object(text)
    local obj = {}
    local found_any = false

    local dblock, d_start, d_end = find_named_block(text, "difficulties", 91, 93)
    local top_text = text
    if dblock and d_start and d_end then
        top_text = text:sub(1, d_start - 1) .. text:sub(d_end + 1)
    end

    local function grab_str(src, key)
        local v = find_json_string_field(src, key)
        if v ~= nil and v ~= "" then
            found_any = true
            return v
        end
        return nil
    end

    local function grab_num(src, key)
        local v = src:match('"' .. key .. '"%s*:%s*(%-?%d+%.?%d*)')
        if v then
            found_any = true
            return tonumber(v)
        end
        return nil
    end

    local function grab_bool(src, key)
        if src:match('"' .. key .. '"%s*:%s*true') then
            found_any = true
            return true
        elseif src:match('"' .. key .. '"%s*:%s*false') then
            found_any = true
            return false
        end
        return nil
    end

    local id = grab_str(top_text, "id")
    if id then obj.id = id end
    local set_id = grab_str(top_text, "set")
    if set_id then obj.set = set_id end
    local artist = grab_str(top_text, "artist")
    if artist then obj.artist = artist end
    local bpm = grab_str(top_text, "bpm")
    if bpm then obj.bpm = bpm end
    local bpm_base = grab_num(top_text, "bpm_base")
    if bpm_base then obj.bpm_base = bpm_base end
    local side = grab_num(top_text, "side")
    if side then obj.side = math.floor(side) end
    local bg = grab_str(top_text, "bg")
    if bg then obj.bg = bg end
    local bg_inv = grab_str(top_text, "bg_inverse")
    if bg_inv then obj.bg_inverse = bg_inv end
    local ap = grab_num(top_text, "audioPreview")
    if ap then obj.audioPreview = math.floor(ap) end
    local ape = grab_num(top_text, "audioPreviewEnd")
    if ape then obj.audioPreviewEnd = math.floor(ape) end
    local sec = grab_str(top_text, "section")
    if sec then obj.section = sec end
    local deleted = grab_bool(top_text, "deleted")
    if deleted ~= nil then obj.deleted = deleted end

    -- Salvage localized blocks (title_localized / name_localized / description_localized)
    for _, loc_key in ipairs({ "title_localized", "name_localized", "description_localized" }) do
        local blk = find_named_block(top_text, loc_key, 123, 125)
        if blk then
            local loc = parse_localized_block(blk)
            if loc then
                obj[loc_key] = loc
                found_any = true
            end
        end
    end

    -- Salvage bg_daynight if present
    local dn_blk = find_named_block(top_text, "bg_daynight", 123, 125)
    if dn_blk then
        local dn = parse_localized_block(dn_blk)
        if dn and dn.day and dn.night then
            obj.bg_daynight = dn
            found_any = true
        end
    end

    -- Fallback single string title/name
    if not obj.title_localized then
        local t = grab_str(top_text, "title")
        if t then obj.title_localized = { en = t } end
    end
    if not obj.name_localized then
        local nm = grab_str(top_text, "name")
        if nm then obj.name_localized = { en = nm } end
    end

    -- Salvage difficulties array objects with full field coverage (ratingClassAlias, bg, overrides, etc.)
    if dblock then
        local diffs = {}
        local i, dn = 2, #dblock
        local in_str, esc, depth, start_i = false, false, 0, nil
        while i <= dn do
            local b = dblock:byte(i)
            if in_str then
                if esc then esc = false
                elseif b == 92 then esc = true
                elseif b == 34 then in_str = false end
            elseif b == 34 then
                in_str = true
            elseif b == 123 then
                if depth == 0 then start_i = i end
                depth = depth + 1
            elseif b == 125 then
                depth = depth - 1
                if depth == 0 and start_i then
                    local item = dblock:sub(start_i, i)
                    local dec_d = utils.json_decode(item)
                    if type(dec_d) == "table" and tonumber(dec_d.ratingClass or dec_d.rating_class) ~= nil then
                        diffs[#diffs + 1] = dec_d
                        found_any = true
                    else
                        local rc = tonumber(item:match('"ratingClass"%s*:%s*(%d+)'))
                        if rc and rc >= 0 and rc <= 4 then
                            local r_str = item:match('"rating"%s*:%s*(%-?%d+)')
                            local d_obj = {
                                ratingClass = rc,
                                rating = r_str and tonumber(r_str) or nil,
                                ratingPlus = (item:match('"ratingPlus"%s*:%s*true') ~= nil),
                                chartDesigner = find_json_string_field(item, "chartDesigner") or "",
                                jacketDesigner = find_json_string_field(item, "jacketDesigner") or "",
                                jacketOverride = (item:match('"jacketOverride"%s*:%s*true') ~= nil),
                                audioOverride = (item:match('"audioOverride"%s*:%s*true') ~= nil),
                            }
                            local alias = tonumber(item:match('"ratingClassAlias"%s*:%s*(%d+)'))
                            if alias then d_obj.ratingClassAlias = math.floor(alias) end
                            local dbg = find_json_string_field(item, "bg")
                            if dbg and dbg ~= "" then d_obj.bg = dbg end
                            local dbgi = find_json_string_field(item, "bg_inverse")
                            if dbgi and dbgi ~= "" then d_obj.bg_inverse = dbgi end
                            local dart = find_json_string_field(item, "artist")
                            if dart and dart ~= "" then d_obj.artist = dart end
                            local dbpm = find_json_string_field(item, "bpm")
                            if dbpm and dbpm ~= "" then d_obj.bpm = dbpm end
                            local dt_blk = find_named_block(item, "title_localized", 123, 125)
                            if dt_blk then
                                local dt = parse_localized_block(dt_blk)
                                if dt then d_obj.title_localized = dt end
                            end
                            diffs[#diffs + 1] = d_obj
                            found_any = true
                        end
                    end
                    start_i = nil
                end
            end
            i = i + 1
        end
        if #diffs > 0 then obj.difficulties = diffs end
    end

    return found_any and obj or nil
end

-- Locate opening '[' of a named top-level array ("songs" or "packs") outside strings
local function find_array_bracket_pos(cleaned, key)
    local needle = '"' .. key .. '"'
    local n = #cleaned
    local pos = 1
    while pos <= n do
        local f = cleaned:find(needle, pos, true)
        if not f then return nil end
        local j = f + #needle
        while j <= n and is_ws_byte(cleaned:byte(j)) do j = j + 1 end
        if j <= n and cleaned:byte(j) == 58 then -- ':'
            j = j + 1
            while j <= n and is_ws_byte(cleaned:byte(j)) do j = j + 1 end
            if j <= n and cleaned:byte(j) == 91 then -- '['
                return j
            end
        end
        pos = f + #needle
    end
    return nil
end

-- Check if position `open_brace_pos` ('{') starts a new song/pack entry object:
-- e.g. `{ "id" : ...` or `{ "idx" : ...` (used to recover when a previous broken item missed a '}')
-- Pure byte scan (NEVER calls cleaned:find on the full string, avoiding O(#cleaned) sandbox charges!).
local function looks_like_entry_start(cleaned, open_brace_pos)
    local n = #cleaned
    local j = open_brace_pos + 1
    while j <= n and is_ws_byte(cleaned:byte(j)) do j = j + 1 end
    if j > n or cleaned:byte(j) ~= 34 then return false end -- '"'
    local key_end = j + 1
    local max_end = math.min(n, j + 8)
    while key_end <= max_end and cleaned:byte(key_end) ~= 34 do
        key_end = key_end + 1
    end
    if key_end > max_end or cleaned:byte(key_end) ~= 34 then return false end
    local key = cleaned:sub(j + 1, key_end - 1)
    if key ~= "id" and key ~= "idx" then return false end
    local k = key_end + 1
    while k <= n and is_ws_byte(cleaned:byte(k)) do k = k + 1 end
    return k <= n and cleaned:byte(k) == 58 -- ':'
end

-- Depth-tracked array element salvager: extracts each top-level {...} inside [...]
-- without swallowing the outer root object, AND recovers if a broken element missed a closing '}'!
local function salvage_array_elements(cleaned, bracket_pos)
    local items = {}
    local skipped = 0
    local n = #cleaned
    local in_str = false
    local esc = false
    local brace_depth = 0
    local bracket_depth = 0
    local obj_start = nil
    local steps = 0

    local function emit_slice(blk)
        local item = utils.json_decode(blk) or salvage_kv_object(blk)
        if type(item) == "table" and (item.id or item.title_localized or item.name_localized) then
            items[#items + 1] = item
        else
            skipped = skipped + 1
        end
    end

    for i = bracket_pos + 1, n do
        steps = steps + 1
        if steps % 1024 == 0 then utils.yield_checkpoint() end
        local b = cleaned:byte(i)
        if in_str then
            if esc then
                esc = false
            elseif b == 92 then
                esc = true
            elseif b == 34 then
                in_str = false
            end
        elseif b == 34 then
            in_str = true
        elseif b == 91 then -- '['
            bracket_depth = bracket_depth + 1
        elseif b == 93 then -- ']'
            if bracket_depth == 0 and brace_depth == 0 then
                break
            end
            if bracket_depth > 0 then
                bracket_depth = bracket_depth - 1
            elseif brace_depth > 0 and obj_start then
                -- Previous entry missed closing '}' before array ended
                emit_slice(cleaned:sub(obj_start, i - 1))
                obj_start = nil
                brace_depth = 0
                break
            end
        elseif b == 123 then -- '{'
            if bracket_depth == 0 and brace_depth == 0 then
                obj_start = i
                brace_depth = 1
            elseif bracket_depth == 0 and brace_depth > 0 and obj_start and looks_like_entry_start(cleaned, i) then
                -- Previous entry had an unclosed '{' and a brand-new song/pack object just began!
                emit_slice(cleaned:sub(obj_start, i - 1))
                obj_start = i
                brace_depth = 1
            else
                brace_depth = brace_depth + 1
            end
        elseif b == 125 then -- '}'
            if brace_depth > 0 then
                brace_depth = brace_depth - 1
            end
            if bracket_depth == 0 and brace_depth == 0 and obj_start then
                emit_slice(cleaned:sub(obj_start, i))
                obj_start = nil
            end
        end
    end
    -- Handle truncated trailing entry if EOF hit mid-object
    if obj_start and obj_start < n then
        emit_slice(cleaned:sub(obj_start, n))
    end
    return items, skipped
end

-- Tolerant parse of JSON text (supports array root, object root, single entry, or broken fragments)
-- Strictly uses 3.2.0-beta APIs only (ark.json.decode + pure-Lua yielding scanner).
-- Returns: parsed_table_or_nil, mode ("strict"|"cleaned"|"salvaged"|"failed"), note
function M.parse_tolerant(raw_text)
    if type(raw_text) ~= "string" or raw_text == "" then
        return nil, "failed", "空 JSON 文本"
    end

    -- 1. Direct C++ strict decode fast path (handles valid multi-MB songlists in milliseconds)
    local strict = utils.json_decode(raw_text)
    if type(strict) == "table" then
        return strict, "strict", nil
    end

    -- 1b. Feature-gated 3.2.1+ native C++ lenient JSON decoder (zero Lua watchdog overhead).
    -- Automatically skipped on 3.2.0-beta where ark.json.decode_lenient is nil.
    if ark and ark.json and type(ark.json.decode_lenient) == "function" then
        local ok_len, res_val, res_info = pcall(ark.json.decode_lenient, raw_text, { allow_salvage = true })
        if ok_len and type(res_val) == "table" then
            local mode = (type(res_info) == "table" and type(res_info.mode) == "string") and res_info.mode or "cleaned"
            local note = "已通过宿主宽容 JSON 解析器自动修复"
            if type(res_info) == "table" then
                if mode == "salvaged" then
                    local salvaged_n = tonumber(res_info.salvaged_count) or 0
                    local skipped_n = tonumber(res_info.skipped_count) or 0
                    -- Recover key/value fields from the handful of syntactically broken slices C++ skipped
                    if type(res_info.skipped_slices) == "table" and #res_info.skipped_slices > 0 then
                        local target_arr = (type(res_info.array_key) == "string" and res_info.array_key ~= "")
                            and res_val[res_info.array_key] or res_val
                        if type(target_arr) == "table" then
                            for _, raw_slice in ipairs(res_info.skipped_slices) do
                                local recovered = salvage_kv_object(raw_slice)
                                if type(recovered) == "table" and (recovered.id or recovered.title_localized or recovered.name_localized) then
                                    target_arr[#target_arr + 1] = recovered
                                    salvaged_n = salvaged_n + 1
                                    if skipped_n > 0 then skipped_n = skipped_n - 1 end
                                end
                            end
                        end
                    end
                    if salvaged_n > 0 then
                        note = string.format("已通过宿主容错抢救出 %d 条记录", salvaged_n)
                        if skipped_n > 0 then
                            note = note .. string.format("（跳过 %d 条无法解析项）", skipped_n)
                        end
                        return res_val, mode, note
                    end
                    -- If nothing at all was salvaged, fall through to single-object kv recovery below
                    res_val = nil
                elseif type(res_info.warnings) == "table" and #res_info.warnings > 0 then
                    note = tostring(res_info.warnings[1])
                elseif mode == "strict" then
                    note = nil
                end
            end
            if res_val ~= nil then
                return res_val, mode, note
            end
        end
    end

    -- 2. Fast UTF-8 BOM strip without regex (3.2.0-beta compatible fallback)
    if raw_text:sub(1, 3) == "\239\187\191" then
        local no_bom = utils.json_decode(raw_text:sub(4))
        if type(no_bom) == "table" then
            return no_bom, "cleaned", "已自动清理 UTF-8 BOM"
        end
    end

    -- 3. Pure-Lua byte-indexed cleaner (BOM + comments + trailing commas, zero regex watchdog hit)
    local cleaned = M.clean_json_text(raw_text)
    if cleaned == "" then
        return nil, "failed", "空 JSON 文本"
    end

    local dec = utils.json_decode(cleaned)
    if type(dec) == "table" then
        return dec, "cleaned", "已自动清理 BOM/注释/尾部多余逗号"
    end

    -- 4. Bare single-song fragment without outer { ... }
    if cleaned:byte(1) == 34 then -- '"'
        local wrapped = utils.json_decode("{" .. cleaned .. "}")
        if type(wrapped) == "table" then
            return wrapped, "cleaned", "已自动补全外层花括号"
        end
    end

    -- 5. Depth-tracked salvager for partially corrupted aggregated songlist / packlist
    if cleaned:byte(1) == 91 then -- '[' root array
        local salvaged_list, skipped = salvage_array_elements(cleaned, 1)
        if #salvaged_list > 0 then
            local note = string.format("从损坏的 JSON 数组中抢救出 %d 条记录", #salvaged_list)
            if skipped > 0 then note = note .. string.format("（跳过 %d 条无法解析项）", skipped) end
            return salvaged_list, "salvaged", note
        end
    else
        local list_key = nil
        local bracket_pos = find_array_bracket_pos(cleaned, "songs")
        if bracket_pos then
            list_key = "songs"
        else
            bracket_pos = find_array_bracket_pos(cleaned, "packs")
            if bracket_pos then list_key = "packs" end
        end
        if list_key and bracket_pos then
            local salvaged_list, skipped = salvage_array_elements(cleaned, bracket_pos)
            if #salvaged_list > 0 then
                local note = string.format("从损坏的 %s 中抢救出 %d 条记录", list_key, #salvaged_list)
                if skipped > 0 then note = note .. string.format("（跳过 %d 条无法解析项）", skipped) end
                return { [list_key] = salvaged_list }, "salvaged", note
            end
        end
    end

    -- 6. Single broken object fallback
    local single = salvage_kv_object(cleaned)
    if single then
        return single, "salvaged", "JSON 语法有误，已通过容错字段提取抢救元数据"
    end

    return nil, "failed", "无法解析 JSON 结构"
end

-- Extract array of pack objects from a parsed packlist document
function M.extract_packs(parsed)
    if type(parsed) ~= "table" then return {} end
    if type(parsed.packs) == "table" then return parsed.packs end
    if parsed[1] and type(parsed[1]) == "table" then return parsed end
    if parsed.id or parsed.name_localized then return { parsed } end
    return {}
end

-- Extract array of song objects from a parsed songlist document
function M.extract_songs(parsed)
    if type(parsed) ~= "table" then return {} end
    if type(parsed.songs) == "table" then return parsed.songs end
    if parsed[1] and type(parsed[1]) == "table" then return parsed end
    if parsed.id or parsed.title_localized or parsed.difficulties then return { parsed } end
    return {}
end

-- Fix Arcaea 7.x packlist section & required fields
function M.repair_pack_entry(raw_pack, opts)
    opts = opts or {}
    local default_section = opts.default_section or "arcaea"
    if not theme.VALID_SECTIONS[default_section] then default_section = "arcaea" end
    local official_pack_ids = opts.official_pack_ids or {}
    local notes = {}

    local p = type(raw_pack) == "table" and utils.deep_copy(raw_pack) or {}
    local orig_id = tostring(p.id or "")
    local pid = utils.sanitize_id(orig_id ~= "" and orig_id or opts.fallback_name or "pack", "pack")

    if orig_id ~= "" and pid ~= orig_id then
        notes[#notes + 1] = "曲包 ID 已规范化: " .. orig_id .. " -> " .. pid
    end
    if official_pack_ids[pid] or pid == "base" or pid == "single" or pid == "favorite" then
        local renamed = "custom_" .. pid
        notes[#notes + 1] = "曲包 ID 与官方冲突，自动重命名: " .. pid .. " -> " .. renamed
        pid = renamed
    end
    p.id = pid

    -- Fix section (Arcaea 7.x valid enum: arcaea | mainstory | mainstory2 | sidestory | collab | variety)
    local raw_sec = utils.lower_ascii(utils.trim(tostring(p.section or "")))
    local mapped = SECTION_ALIASES[raw_sec]
    if not mapped or not theme.VALID_SECTIONS[mapped] then
        if raw_sec ~= "" then
            notes[#notes + 1] = "修正非法 section '" .. raw_sec .. "' -> '" .. default_section .. "'"
        else
            notes[#notes + 1] = "补全缺失 section -> '" .. default_section .. "'"
        end
        p.section = default_section
    elseif mapped ~= raw_sec then
        notes[#notes + 1] = "映射兼容 section '" .. raw_sec .. "' -> '" .. mapped .. "'"
        p.section = mapped
    else
        p.section = mapped
    end

    if type(p.name_localized) ~= "table" then
        p.name_localized = { en = tostring(p.name or opts.fallback_name or pid) }
        notes[#notes + 1] = "补全 name_localized"
    end
    if not p.name_localized.en or utils.trim(p.name_localized.en) == "" then
        p.name_localized.en = utils.pick_localized(p.name_localized, opts.fallback_name or pid)
    end

    if type(p.description_localized) ~= "table" then
        p.description_localized = { en = "Imported via Chart Studio" }
    elseif not p.description_localized.en or p.description_localized.en == "" then
        p.description_localized.en = utils.pick_localized(p.description_localized, "Imported via Chart Studio")
    end

    if p.plus_character == nil then p.plus_character = -1 end
    if p.custom_banner == nil then p.custom_banner = true end
    if type(p.pack_parent) == "string" and p.pack_parent == pid then
        p.pack_parent = nil
    end

    return {
        original_id = orig_id,
        id = pid,
        pack_obj = p,
        notes = notes,
    }
end

-- Inspect AFF content quickly to infer BPM, audio offset, and rough difficulty rating
function M.infer_from_aff(aff_text)
    if type(aff_text) ~= "string" or aff_text == "" then return {} end
    local sample = (#aff_text > 196608) and aff_text:sub(1, 196608) or aff_text
    local bpm_first, bpm_min, bpm_max = nil, nil, nil
    local notes_cnt, max_t = 0, 0
    local line_cnt = 0
    local sample_n = #sample
    local spos = 1
    while spos <= sample_n and line_cnt <= 4500 do
        local cend = spos + 4095
        if cend < sample_n then
            while cend < sample_n and sample:byte(cend) ~= 10 do cend = cend + 1 end
        else
            cend = sample_n
        end
        local chunk = sample:sub(spos, cend)
        spos = cend + 1
        for line in chunk:gmatch("[^\r\n]+") do
            line_cnt = line_cnt + 1
            if line_cnt % 128 == 0 then utils.yield_checkpoint() end
            if line_cnt > 4500 then break end
            local a, z = 1, #line
            while a <= z and line:byte(a) <= 32 do a = a + 1 end
            while z >= a and line:byte(z) <= 32 do z = z - 1 end
            local t = (a <= z) and line:sub(a, z) or ""
            if t:sub(1, 6) == "timing" and t:sub(1, 11) ~= "timinggroup" then
                local _, bs = t:match("^timing%((%-?%d+)%s*,%s*(%-?%d+%.?%d*)")
                local bv = tonumber(bs)
                if bv and math.abs(bv) > 0 then
                    local ab = math.abs(bv)
                    if not bpm_first then bpm_first = ab end
                    if not bpm_min or ab < bpm_min then bpm_min = ab end
                    if not bpm_max or ab > bpm_max then bpm_max = ab end
                end
            elseif t:sub(1, 1) == "(" then
                local ms = tonumber(t:match("^%((%d+)"))
                if ms then
                    notes_cnt = notes_cnt + 1
                    if ms > max_t then max_t = ms end
                end
            elseif t:sub(1, 4) == "hold" or t:sub(1, 3) == "arc" then
                local ms1, ms2 = t:match("%((%d+)%s*,%s*(%d+)")
                ms1, ms2 = tonumber(ms1), tonumber(ms2)
                if ms1 then
                    notes_cnt = notes_cnt + 1
                    if ms2 and ms2 > max_t then max_t = ms2 end
                end
            end
        end
    end

    local dur_sec = math.max(10.0, max_t / 1000.0)
    local nps = notes_cnt / dur_sec
    local est_rating = utils.clamp(math.floor(nps * 1.45 + 3.0), 1, 11)
    local bpm_str
    if bpm_min and bpm_max then
        if math.abs(bpm_max - bpm_min) < 0.5 then
            bpm_str = tostring(math.floor(bpm_first + 0.5))
        else
            bpm_str = string.format("%d-%d", math.floor(bpm_min + 0.5), math.floor(bpm_max + 0.5))
        end
    end
    return {
        bpm = bpm_str,
        bpm_base = bpm_first,
        est_rating = est_rating,
        notes_cnt = notes_cnt,
        duration_ms = max_t,
    }
end

local function is_bg_available_in_package(bg_id, bg_set, probe_available)
    if type(bg_id) ~= "string" or bg_id == "" then return false end
    local low = utils.lower_ascii(bg_id)
    if bg_set and bg_set[low] then return true end
    if not probe_available then
        -- When running without a mounted native game asset list (e.g. unit test mock),
        -- assume well-known vanilla base backgrounds exist unless overridden locally.
        if low == "base_light" or low == "base_conflict" or low == "single_light"
            or low == "single_conflict" or low == "single2_light" or low == "single2_conflict" then
            return true
        end
    end
    return false
end

-- Repair & validate a song candidate combining songlist metadata + discovered folder files + AFF hints + BG availability.
-- Returns: { ok_min_playable, song_id, pack_id, song_obj, rating_class, declared_class_mask,
--            missing_required, repair_notes, warnings, bg_id, bg_status, bg_source, ... }
function M.repair_and_validate_song(raw_song, assets, opts)
    opts = opts or {}
    assets = assets or {}
    local official_song_ids = opts.official_song_ids or {}
    local pack_id_remap = opts.pack_id_remap or {}
    local default_pack_id = opts.default_pack_id or "chart_studio_custom"
    local folder_name = opts.folder_name or "custom_song"
    local aff_hints = opts.aff_hints or {}
    local available_bg_set = opts.available_bg_set
    local bg_probe_available = (opts.bg_probe_available == true)

    local missing_required = {}
    local repair_notes = {}
    local warnings = {}

    local obj = type(raw_song) == "table" and utils.deep_copy(raw_song) or {}

    -- 1. Check minimum playable media requirements: at least 1 AFF + at least 1 OGG audio
    local aff_map = assets.aff_files or {}
    local function get_rc_entry(tbl, rc)
        if type(tbl) ~= "table" then return nil end
        return tbl[rc] or tbl[tostring(rc)]
    end
    local has_aff = false
    local first_rc = nil
    local mask = 0
    for rc = 0, 4 do
        local af = get_rc_entry(aff_map, rc)
        if type(af) == "string" and af ~= "" then
            has_aff = true
            mask = mask | (1 << rc)
            if first_rc == nil then first_rc = rc end
        end
    end
    if not has_aff then
        missing_required[#missing_required + 1] = "缺少谱面文件 (*.aff)"
    end

    local has_audio = (assets.audio_file and assets.audio_file ~= "")
    if not has_audio and type(assets.audio_files) == "table" then
        for _, v in pairs(assets.audio_files) do
            if v and v ~= "" then has_audio = true break end
        end
    end
    if not has_audio then
        missing_required[#missing_required + 1] = "缺少音频文件 (base.ogg / *.ogg)"
    end

    -- 2. Resolve safe unique non-official song_id
    local orig_id = tostring(obj.id or "")
    local sid = utils.sanitize_id(orig_id ~= "" and orig_id or folder_name, "song")
    if orig_id == "" then
        repair_notes[#repair_notes + 1] = "缺少 song_id，已从目录名推断: " .. sid
    elseif orig_id ~= sid then
        repair_notes[#repair_notes + 1] = "song_id 已规范化: " .. orig_id .. " -> " .. sid
    end
    if official_song_ids[sid] then
        local renamed = "cs_" .. sid
        repair_notes[#repair_notes + 1] = "song_id 与官方曲目冲突，已自动隔离: " .. sid .. " -> " .. renamed
        sid = renamed
    end
    obj.id = sid

    -- 3. Resolve target pack_id
    local raw_set = tostring(obj.set or opts.pack_id or "")
    local low_set = utils.lower_ascii(raw_set)
    local is_official_or_arcaea = (low_set == "arcaea" or low_set == "base" or low_set == "single" or low_set == "favorite")
        or (opts.official_pack_ids and opts.official_pack_ids[raw_set] == true)
    local existing_custom = opts.existing_custom_pack_ids or {}
    local target_pack = pack_id_remap[raw_set] or (raw_set ~= "" and raw_set) or default_pack_id
    local set_status = "existing"
    if raw_set == "" then
        target_pack = default_pack_id
        set_status = "unset"
    elseif pack_id_remap[raw_set] then
        target_pack = pack_id_remap[raw_set]
        set_status = "planned_packlist"
    elseif is_official_or_arcaea then
        target_pack = default_pack_id
        set_status = "official_or_arcaea"
        repair_notes[#repair_notes + 1] = "songlist 指向官方/Arcaea 曲包 (" .. raw_set .. ")，默认归入自制包（可在导入确认中改选目标曲包）"
    elseif existing_custom[raw_set] then
        target_pack = raw_set
        set_status = "existing"
    else
        set_status = "missing"
        repair_notes[#repair_notes + 1] = "songlist 指定的曲包 '" .. raw_set .. "' 当前不存在，可选择现有曲包或自动创建"
    end
    obj.set = target_pack

    -- 4. Title & Artist repair
    if type(obj.title_localized) ~= "table" or utils.pick_localized(obj.title_localized, "") == "" then
        local inferred_title = utils.trim(folder_name:gsub("_", " "))
        if inferred_title == "" then inferred_title = sid end
        obj.title_localized = { en = inferred_title }
        repair_notes[#repair_notes + 1] = "缺少曲名，已自动补全: " .. inferred_title
    elseif not obj.title_localized.en or obj.title_localized.en == "" then
        obj.title_localized.en = utils.pick_localized(obj.title_localized, sid)
    end

    if type(obj.artist) ~= "string" or utils.trim(obj.artist) == "" then
        obj.artist = "Unknown Artist"
        repair_notes[#repair_notes + 1] = "缺少曲师，已设为 Unknown Artist"
    end

    -- 5. BPM repair from AFF timing()
    local hint_any = aff_hints[2] or aff_hints[3] or aff_hints[4] or aff_hints[1] or aff_hints[0] or {}
    local bpm_base = tonumber(obj.bpm_base)
    if not bpm_base or bpm_base <= 0 then
        local from_str = tonumber(tostring(obj.bpm or ""):match("(%d+%.?%d*)"))
        bpm_base = from_str or hint_any.bpm_base or 120
        obj.bpm_base = bpm_base
        repair_notes[#repair_notes + 1] = "补全 bpm_base = " .. tostring(math.floor(bpm_base + 0.5))
    end
    if type(obj.bpm) ~= "string" or utils.trim(obj.bpm) == "" then
        obj.bpm = hint_any.bpm or tostring(math.floor(bpm_base + 0.5))
        repair_notes[#repair_notes + 1] = "补全 bpm = " .. obj.bpm
    end

    -- 6. Side, BG availability reconciliation, audioPreview, date, version + auto-unlock flags
    obj.idx = nil
    obj.deleted = nil
    obj.purchase = ""
    local side = tonumber(obj.side)
    if side == nil or side < 0 or side > 7 then
        obj.side = 0
    else
        obj.side = math.floor(side)
    end

    local orig_bg = (type(obj.bg) == "string") and utils.trim(obj.bg) or ""
    local fallback_bg = (obj.side == 1) and "base_conflict" or "base_light"
    local has_local_bg = (type(assets.bg_file) == "string" and assets.bg_file ~= "")
    local bg_status = "native_ok"
    local bg_source = ""

    if orig_bg ~= "" and is_bg_available_in_package(orig_bg, available_bg_set, bg_probe_available) then
        bg_status = "native_ok"
        bg_source = orig_bg
        -- Package already contains the requested native BG; only use local BG if user explicitly
        -- didn't match a native package BG (keep local bg file as unknown asset if enabled).
        if has_local_bg and assets.bg_auto_matched_missing then
            assets.bg_file = nil
            has_local_bg = false
        end
    elseif has_local_bg then
        bg_status = "local_matched"
        bg_source = utils.basename(assets.bg_file)
        if orig_bg == "" then
            obj.bg = fallback_bg
        end
        repair_notes[#repair_notes + 1] = string.format(
            "背景 '%s' 将随包导入本地图片 (%s)",
            orig_bg ~= "" and orig_bg or "default",
            bg_source)
        -- Prevent broken/missing bg_daynight or bg_inverse from causing black screen over our imported custom BG
        if type(obj.bg_daynight) == "table" then
            local d_ok = is_bg_available_in_package(obj.bg_daynight.day, available_bg_set, bg_probe_available)
            local n_ok = is_bg_available_in_package(obj.bg_daynight.night, available_bg_set, bg_probe_available)
            if not d_ok or not n_ok then
                obj.bg_daynight = nil
                warnings[#warnings + 1] = "已清理缺失的 bg_daynight 字段以确保自定义背景正常显示"
            end
        end
        if type(obj.bg_inverse) == "string" and obj.bg_inverse ~= "" and bg_probe_available
            and not is_bg_available_in_package(obj.bg_inverse, available_bg_set, true) then
            obj.bg_inverse = nil
        end
    elseif orig_bg == "" then
        obj.bg = fallback_bg
        bg_status = "native_ok"
        bg_source = fallback_bg
    elseif bg_probe_available then
        bg_status = "missing_fallback"
        bg_source = fallback_bg
        warnings[#warnings + 1] = string.format("包体与目录均缺少背景 '%s'，已回退为 %s", orig_bg, fallback_bg)
        obj.bg = fallback_bg
        if type(obj.bg_inverse) == "string" and obj.bg_inverse ~= ""
            and not is_bg_available_in_package(obj.bg_inverse, available_bg_set, true) then
            obj.bg_inverse = nil
        end
        if type(obj.bg_daynight) == "table" then
            local d_ok = is_bg_available_in_package(obj.bg_daynight.day, available_bg_set, true)
            local n_ok = is_bg_available_in_package(obj.bg_daynight.night, available_bg_set, true)
            if not d_ok or not n_ok then
                obj.bg_daynight = nil
            end
        end
    else
        bg_status = "native_ok"
        bg_source = orig_bg
    end

    local ap = tonumber(obj.audioPreview) or 0
    local ape = tonumber(obj.audioPreviewEnd) or 0
    if ape <= ap then
        local dur = hint_any.duration_ms or 120000
        ap = math.min(math.floor(dur * 0.25), 30000)
        ape = math.min(dur, ap + 25000)
    end
    obj.audioPreview = math.max(0, math.floor(ap))
    obj.audioPreviewEnd = math.max(obj.audioPreview + 5000, math.floor(ape))
    if not tonumber(obj.date) then obj.date = os and os.time and os.time() or 1700000000 end
    if type(obj.version) ~= "string" or obj.version == "" then obj.version = "Studio" end
    obj.remote_dl = false
    obj.world_unlock = false
    obj.byd_local_unlock = true

    -- 7. Difficulties reconciliation: preserve explicit rating == 0, check per-diff bg availability
    local existing_by_rc = {}
    if type(obj.difficulties) == "table" then
        for _, d in ipairs(obj.difficulties) do
            if type(d) == "table" then
                local rc = tonumber(d.ratingClass ~= nil and d.ratingClass or d.rating_class)
                if rc and rc >= 0 and rc <= 4 then
                    existing_by_rc[rc] = d
                end
            end
        end
    end

    local repaired_diffs = {}
    local preferred_rc = (get_rc_entry(aff_map, 2) and 2) or (get_rc_entry(aff_map, 3) and 3)
        or (get_rc_entry(aff_map, 4) and 4) or first_rc or 2
    for rc = 0, 4 do
        local af_rc = get_rc_entry(aff_map, rc)
        local has_this_aff = (type(af_rc) == "string" and af_rc ~= "")
        local ed = existing_by_rc[rc]
        if has_this_aff or rc <= 2 then
            local hint = aff_hints[rc] or {}
            local raw_rating = (ed ~= nil and ed.rating ~= nil) and tonumber(ed.rating) or nil
            local rating = raw_rating
            local rating_plus = (ed and (ed.ratingPlus == true or ed.rating_plus == true)) or false
            if not has_this_aff then
                rating = -1
                rating_plus = false
            elseif rating == nil or rating < 0 then
                -- Only estimate when rating is missing or placeholder (-1); preserve explicit rating == 0!
                rating = hint.est_rating or (rc == 0 and 3 or (rc == 1 and 6 or 9))
                repair_notes[#repair_notes + 1] = string.format("估算 %s 定级 = %d", theme.DIFF_NAMES[rc], rating)
            else
                rating = math.floor(rating)
            end
            local d_entry = {
                ratingClass = rc,
                chartDesigner = (ed and tostring(ed.chartDesigner or ed.chart_designer or "")) or "",
                jacketDesigner = (ed and tostring(ed.jacketDesigner or ed.jacket_designer or "")) or "",
                rating = rating,
                ratingPlus = rating_plus,
                world_unlock = false,
                hidden_until = "",
            }
            if ed and tonumber(ed.ratingClassAlias or ed.rating_class_alias) then
                d_entry.ratingClassAlias = math.floor(tonumber(ed.ratingClassAlias or ed.rating_class_alias))
            end
            if ed and has_this_aff then
                if type(ed.ark_difficulty_label) == "string" then d_entry.ark_difficulty_label = ed.ark_difficulty_label end
                if type(ed.ark_difficulty_color) == "string" then d_entry.ark_difficulty_color = ed.ark_difficulty_color end
                d_entry.ark_diff_side = tonumber(ed.ark_diff_side)
            end
            if ed and (ed.jacketOverride or ed.jacket_override) then d_entry.jacketOverride = true end
            if ed and (ed.audioOverride or ed.audio_override) then d_entry.audioOverride = true end
            if ed and type(ed.bg) == "string" and ed.bg ~= "" then
                local local_dbg = get_rc_entry(assets.bg_files, rc)
                local has_local_dbg = (type(local_dbg) == "string" and local_dbg ~= "")
                if has_local_dbg or not bg_probe_available or is_bg_available_in_package(ed.bg, available_bg_set, true) then
                    d_entry.bg = ed.bg
                else
                    warnings[#warnings + 1] = string.format("%s 难度背景 '%s' 不存在，已继承主背景", theme.DIFF_NAMES[rc], ed.bg)
                end
            end
            if ed and type(ed.bg_inverse) == "string" and ed.bg_inverse ~= "" then
                if not bg_probe_available or is_bg_available_in_package(ed.bg_inverse, available_bg_set, true) then
                    d_entry.bg_inverse = ed.bg_inverse
                end
            end
            if ed and type(ed.title_localized) == "table" then d_entry.title_localized = ed.title_localized end
            if ed and type(ed.artist) == "string" and ed.artist ~= "" then d_entry.artist = ed.artist end
            if ed and type(ed.bpm) == "string" and ed.bpm ~= "" then d_entry.bpm = ed.bpm end
            repaired_diffs[#repaired_diffs + 1] = d_entry
        end
    end
    obj.difficulties = repaired_diffs

    if not assets.jacket_file or assets.jacket_file == "" then
        warnings[#warnings + 1] = "缺少曲绘图片，将自动生成占位曲绘"
    end

    return {
        ok_min_playable = (#missing_required == 0),
        song_id = sid,
        original_id = orig_id,
        pack_id = target_pack,
        raw_set = raw_set,
        set_status = set_status,
        song_obj = obj,
        rating_class = preferred_rc,
        declared_class_mask = mask,
        missing_required = missing_required,
        repair_notes = repair_notes,
        warnings = warnings,
        bg_id = orig_bg ~= "" and orig_bg or obj.bg,
        bg_status = bg_status,
        bg_source = bg_source,
        bg_file = assets.bg_file,
    }
end

return M
