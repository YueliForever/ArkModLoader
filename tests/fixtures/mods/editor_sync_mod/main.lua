-- M2.4 Demo Mod (Example 7): Real-Time PC Chart Editor Sync Bridge
-- Listens strictly on loopback 127.0.0.1 (raw TCP JSON-lines + RFC 6455 WebSocket).
-- Pair with `adb forward tcp:24680 tcp:24680` and `tools/ipc_client/editor_sync_client.py`.

local DEFAULT_PORT = 24680
if _G.ARK_EDITOR_SYNC_PORT ~= nil then
    DEFAULT_PORT = tonumber(_G.ARK_EDITOR_SYNC_PORT) or DEFAULT_PORT
end

local function json_escape(s)
    s = tostring(s or "")
    s = s:gsub("\\", "\\\\"):gsub('"', '\\"'):gsub("\n", "\\n"):gsub("\r", "\\r"):gsub("\t", "\\t")
    return '"' .. s .. '"'
end

local function extract_str(json, key)
    local _, val_start = json:find('"' .. key .. '"%s*:%s*"')
    if not val_start then return nil end
    local i = val_start + 1
    local len = #json
    local chunks = {}
    while i <= len do
        local ch = json:sub(i, i)
        if ch == '"' then
            return table.concat(chunks)
        elseif ch == "\\" and i < len then
            local nxt = json:sub(i + 1, i + 1)
            local map = { ["\\"] = "\\", ['"'] = '"', ["/"] = "/", b = "\b", f = "\f", n = "\n", r = "\r", t = "\t" }
            chunks[#chunks + 1] = map[nxt] or nxt
            i = i + 2
        else
            chunks[#chunks + 1] = ch
            i = i + 1
        end
    end
    return nil
end

local function extract_num(json, key)
    local pat = '"' .. key .. '"%s*:%s*(-?%d+%.?%d*)'
    local v = json:match(pat)
    return v and tonumber(v) or nil
end

local function extract_bool(json, key)
    local v = json:match('"' .. key .. '"%s*:%s*(%a+)')
    if v == "true" then return true end
    if v == "false" then return false end
    return nil
end

local function reply_json(client_id, ok, extra)
    local parts = { '"ok":' .. (ok and "true" or "false") }
    if extra then
        for k, v in pairs(extra) do
            if type(v) == "number" then
                parts[#parts + 1] = json_escape(k) .. ":" .. tostring(v)
            elseif type(v) == "boolean" then
                parts[#parts + 1] = json_escape(k) .. ":" .. (v and "true" or "false")
            elseif type(v) == "string" then
                parts[#parts + 1] = json_escape(k) .. ":" .. json_escape(v)
            end
        end
    end
    ark.ipc.send(client_id, "{" .. table.concat(parts, ",") .. "}")
end

local function handle_command(client_id, payload)
    local cmd = extract_str(payload, "cmd")
    if not cmd then
        reply_json(client_id, false, { error = "missing cmd" })
        return
    end

    if cmd == "ping" then
        reply_json(client_id, true, { pong = true, port = ark.ipc.port() })
        return
    end

    if cmd == "snapshot" then
        local sc = ark.scenes.current()
        local st = ark.game.get_state()
        local spd, factor, cur_bpm = ark.game.get_scroll_speed()
        reply_json(client_id, true, {
            scene = sc and sc.name or "none",
            active = st and st.active or false,
            time_ms = st and st.time_ms or 0,
            paused = st and st.paused or false,
            revision = ark.game.get_chart_revision(),
            scroll_speed = spd or 0,
            scroll_factor = factor or 0,
            current_bpm = cur_bpm or 0,
            hot_rebuild = ark.game.has_hot_rebuild(),
            sandbox = ark.get_sandbox_mode()
        })
        return
    end

    if cmd == "seek" then
        local t = extract_num(payload, "time_ms") or 0
        local rn = extract_bool(payload, "reset_notes")
        local rs = extract_bool(payload, "reset_score")
        local ok = ark.game.seek(t, rn ~= false, rs == true)
        reply_json(client_id, ok, { time_ms = t })
        return
    end

    if cmd == "freeze" then
        local en = extract_bool(payload, "enabled")
        local t = extract_num(payload, "time_ms")
        local ok = (t ~= nil) and ark.game.set_time_frozen(en == true, t) or ark.game.set_time_frozen(en == true)
        reply_json(client_id, ok, { frozen = ark.game.is_time_frozen() })
        return
    end

    if cmd == "set_side" then
        local side = extract_num(payload, "side") or 0
        local track = extract_str(payload, "track") or ""
        local bg = extract_str(payload, "bg") or ""
        local ok = ark.game.set_side(side, track, bg)
        reply_json(client_id, ok, { side = side })
        return
    end

    if cmd == "set_meta" then
        local title = extract_str(payload, "title") or ""
        local artist = extract_str(payload, "artist") or ""
        local diff = extract_str(payload, "difficulty") or ""
        local jacket = extract_str(payload, "jacket") or ""
        local ok = ark.game.set_metadata(title, artist, diff, jacket)
        reply_json(client_id, ok, { title = title, artist = artist })
        return
    end

    if cmd == "set_scroll_speed" then
        local speed = extract_num(payload, "speed")
        if not speed then
            reply_json(client_id, false, { error = "missing speed" })
            return
        end
        local ok, rev_or_err = ark.game.set_scroll_speed(speed)
        if ok then
            reply_json(client_id, true, { revision = rev_or_err, speed = speed })
        else
            reply_json(client_id, false, { error = tostring(rev_or_err) })
        end
        return
    end

    if cmd == "set_bpm_base" then
        local bpm = extract_num(payload, "bpm_base")
        local ok, rev_or_err = ark.game.set_bpm_base(bpm)
        if ok then
            reply_json(client_id, true, { revision = rev_or_err })
        else
            reply_json(client_id, false, { error = tostring(rev_or_err) })
        end
        return
    end

    if cmd == "add_tap" then
        local t = extract_num(payload, "time_ms") or 0
        local lane = extract_num(payload, "lane") or 1
        local expected = extract_num(payload, "expected_revision")
        local opts = expected and { expected_revision = expected } or nil
        local ok, rev_or_err = ark.game.add_note({ type = "tap", time_ms = t, lane = lane }, opts)
        if ok then
            reply_json(client_id, true, { revision = rev_or_err })
        else
            reply_json(client_id, false, { error = tostring(rev_or_err) })
        end
        return
    end

    if cmd == "apply_aff" then
        local aff = extract_str(payload, "aff")
        if not aff then
            reply_json(client_id, false, { error = "missing aff" })
            return
        end
        local preserve = extract_num(payload, "preserve_time_ms")
        local expected = extract_num(payload, "expected_revision")
        local opts = {}
        if preserve then opts.preserve_time_ms = preserve end
        if expected then opts.expected_revision = expected end
        local ok, rev_or_err = ark.game.apply_chart_aff(aff, opts)
        if ok then
            reply_json(client_id, true, { revision = rev_or_err })
        else
            reply_json(client_id, false, { error = tostring(rev_or_err) })
        end
        return
    end

    if cmd == "spawn_sandbox" then
        local ok, err = ark.game.spawn_sandbox({
            title = extract_str(payload, "title") or "Editor Sync Preview",
            artist = extract_str(payload, "artist") or "Live IPC",
            difficulty_text = extract_str(payload, "difficulty") or "EDITOR",
            blank = extract_bool(payload, "blank") ~= false,
            suppress_finish = true
        })
        if ok then
            reply_json(client_id, true, { pending = true })
        else
            reply_json(client_id, false, { error = tostring(err) })
        end
        return
    end

    reply_json(client_id, false, { error = "unknown cmd: " .. cmd })
end

if ark.ipc then
    local ok, port_or_err = ark.ipc.start_server(DEFAULT_PORT)
    if ok then
        ark.ipc.on_message(function(client_id, payload, _is_ws)
            handle_command(client_id, payload)
        end)
        ark.log("info", "Editor Sync IPC listening on 127.0.0.1:" .. tostring(port_or_err))
    else
        ark.log("warn", "Editor Sync IPC failed to start: " .. tostring(port_or_err))
    end
end
