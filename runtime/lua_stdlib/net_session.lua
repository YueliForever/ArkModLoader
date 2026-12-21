-- Single-origin HTTPS sessions for chart services. A mod owns login and refresh.
local M = {}

local function normalize(origin)
    if type(origin) ~= "string" then return end
    local host = origin:lower():match("^https://([%w%.%-]+:?%d*)/?$")
    if not host or host:find(":$") or host:find("^:") then return end
    return "https://" .. host:gsub(":443$", "")
end

local months = {jan=1, feb=2, mar=3, apr=4, may=5, jun=6, jul=7, aug=8, sep=9, oct=10, nov=11, dec=12}
local function http_time(s)
    -- RFC 1123 in UTC. The sandbox does not expose the system's local time zone.
    local d, m, y, h, i, sec = s:lower():match("(%d%d?) (%a%a%a) (%d%d%d%d) (%d%d):(%d%d):(%d%d) gmt$")
    if not d or not months[m] then return end
    d, m, y, h, i, sec = tonumber(d), months[m], tonumber(y), tonumber(h), tonumber(i), tonumber(sec)
    if d < 1 or d > 31 or h > 23 or i > 59 or sec > 59 then return end
    if m <= 2 then y, m = y - 1, m + 12 end
    local days = y*365 + y//4 - y//100 + y//400 + (153*(m-3)+2)//5 + d - 719469
    return ((days*24 + h)*60 + i)*60 + sec
end

local function valid_cookie(c)
    return type(c) == "table" and type(c.name) == "string" and c.name:match("^[%w_%.%-]+$")
        and type(c.value) == "string" and not c.value:find("[%c;,]")
        and type(c.path) == "string" and c.path:sub(1, 1) == "/" and not c.path:find("%c")
        and #c.name + #c.value + #c.path <= 4096
        and (not c.expires or type(c.expires) == "number")
end

local function parse_cookie(line, host, path, now)
    if #line > 4096 or line:find("%c") then return end
    local pair, suffix = line:match("^%s*([^;]+)(.*)$")
    if not pair then return end
    local name, value = pair:match("^([%w_%.%-]+)=(.*)$")
    if not name then return end
    local dir = path:match("^(.+)/") or "/"
    local c = {name=name, value=value, path=dir}
    local age, domain, secure, explicit_path
    for attr in suffix:gmatch("[^;]+") do
        local k, v = attr:match("^%s*([%w%-]+)%s*=?%s*(.-)%s*$")
        k = k and k:lower()
        if k == "path" and v:sub(1, 1) == "/" then c.path, explicit_path = v, true
        elseif k == "max-age" and v:match("^%-?%d+$") then age = tonumber(v)
        elseif k == "expires" then c.expires = http_time(v)
        elseif k == "domain" then domain = v:lower():gsub("^%.", "")
        elseif k == "secure" then secure = true end
    end
    -- Parent-domain cookies can be accepted, but are never shared with another origin.
    if domain and domain ~= host and (not domain:find("%.") or host:sub(-#domain-1) ~= "."..domain) then return end
    if name:match("^__Secure%-") and not secure then return end
    if name:match("^__Host%-") and (not secure or domain or not explicit_path or c.path ~= "/") then return end
    if age then c.expires = now + math.min(315360000, math.max(0, age)) end
    if valid_cookie(c) then return c end
end

local function tokens_ok(access, refresh, expires)
    return (access == nil or (type(access) == "string" and not access:find("[%c%s]") and #access > 0))
        and (refresh == nil or (type(refresh) == "string" and #refresh > 0))
        and (expires == nil or (type(expires) == "number" and expires >= 0 and expires < math.huge))
end

function M.new(origin, slot)
    origin, slot = normalize(origin), slot or "session"
    if not origin or type(slot) ~= "string" or #slot > 96 or not slot:match("^[%w_%.%-]+$") then
        return nil, "expected HTTPS origin and slot"
    end
    local host = origin:match("^https://([^:]+)")
    local jar, generation, revision = {}, 0, 0
    local access, refresh, expires
    local session = {}

    local function prune(now)
        for n = #jar, 1, -1 do
            if jar[n].expires and jar[n].expires <= now then table.remove(jar, n) end
        end
    end

    local function accept(response, request_url)
        local url = response.final_url or request_url
        local site, path = url:match("^(https://[^/?#]+)([^?#]*)")
        if response.error or normalize(site) ~= origin then return end
        local now = ark.net.unix_time()
        prune(now)
        for _, raw in ipairs(response.set_cookies or {}) do
            -- Foundation can coalesce fields. Only split at a new name=value pair.
            for line in raw:gsub(",%s*([%w_%.%-]+)=", "\n%1="):gmatch("[^\n]+") do
                local c = parse_cookie(line, host, path, now)
                if c then
                    for n = #jar, 1, -1 do
                        if jar[n].name == c.name and jar[n].path == c.path then table.remove(jar, n) end
                    end
                    if not c.expires or c.expires > now then
                        if #jar >= 128 then table.remove(jar, 1) end
                        jar[#jar+1] = c
                    end
                    revision = revision + 1
                end
            end
        end
    end

    function session:set_tokens(token, refresh_token, expires_at)
        if not tokens_ok(token, refresh_token, expires_at) then return nil, "invalid tokens" end
        access, refresh, expires = token, refresh_token, expires_at
        revision = revision + 1
        return true
    end

    function session:tokens()
        local usable = access and (not expires or expires > ark.net.unix_time())
        return usable and access or nil, refresh, expires
    end

    function session:status()
        prune(ark.net.unix_time())
        return {has_token=self:tokens() ~= nil, has_refresh=refresh ~= nil,
                expires_at=expires, cookie_count=#jar}
    end

    function session:request(spec, on_complete, on_progress)
        if type(spec) ~= "table" or spec.url or spec.endpoint or type(spec.path) ~= "string"
            or spec.path:sub(1, 1) ~= "/" or spec.path:sub(1, 2) == "//" or spec.path:find("[\\%c#]")
            or type(on_complete) ~= "function" then return nil, "expected local path and callback" end
        local req, headers, present = {}, {}, {}
        for k,v in pairs(spec) do req[k] = v end
        for k,v in pairs(spec.headers or {}) do
            if type(k) ~= "string" or k:lower() == "host" then return nil, "invalid session header" end
            headers[k], present[k:lower()] = v, true
        end
        req.url, req.path, req.headers = origin .. spec.path, nil, headers
        -- Receive 3xx responses so cookies are applied to the next path explicitly.
        if spec.follow_redirects then return nil, "handle session redirects explicitly" end
        req.follow_redirects = false
        local token = self:tokens()
        if token and not present.authorization then headers.Authorization = "Bearer " .. token end
        prune(ark.net.unix_time())
        local path, matches = spec.path:match("^[^?]*"), {}
        for _, c in ipairs(jar) do
            local prefix = c.path:sub(-1) == "/" and c.path or c.path .. "/"
            if path == c.path or path:sub(1, #prefix) == prefix then matches[#matches+1] = c end
        end
        if #matches > 0 and not present.cookie then
            table.sort(matches, function(a, b) return #a.path > #b.path end)
            local values = {}
            for i, c in ipairs(matches) do values[i] = c.name .. "=" .. c.value end
            headers.Cookie = table.concat(values, "; ")
        end
        local sent = generation
        return ark.net.request(req, function(resp, id)
            if sent ~= generation then return on_complete({status=0, error="session_changed"}, id) end
            accept(resp, req.url)
            on_complete(resp, id)
        end, on_progress)
    end

    local function store(op, value, cb)
        local stamp = revision
        local function done(resp)
            local ok = resp.status == 204 and not resp.error
            local reason = resp.error
            if op == "load" and stamp ~= revision then
                reason = "session_changed"
            elseif op == "load" and resp.status == 404 then
                reason = "not_found"
            elseif op == "load" and resp.status == 200 and not reason then
                local data = ark.json.decode(resp.body)
                ok = type(data) == "table" and data.version == 1 and type(data.cookies) == "table"
                    and #data.cookies <= 128 and tokens_ok(data.access, data.refresh, data.expires)
                if ok then
                    for _, c in ipairs(data.cookies) do
                        if not valid_cookie(c) or not c.expires then ok = false break end
                    end
                end
                if ok then
                    generation, revision = generation + 1, revision + 1
                    access, refresh, expires, jar = data.access, data.refresh, data.expires, data.cookies
                    prune(ark.net.unix_time())
                else reason = "invalid_session" end
            end
            if cb then cb(ok, reason) end
        end
        return ark.net.credential({op=op, origin=origin, slot=slot, value=value}, done)
    end

    function session:save(cb)
        prune(ark.net.unix_time())
        local persistent = {}
        for _, c in ipairs(jar) do
            if c.expires then persistent[#persistent+1] = c end
        end
        local blob, err = ark.json.encode({version=1, access=access, refresh=refresh,
                                         expires=expires, cookies=persistent})
        if not blob then return nil, err end
        return store("save", blob, cb)
    end

    function session:restore(cb) return store("load", nil, cb) end

    function session:clear(cb)
        generation, revision = generation + 1, revision + 1
        access, refresh, expires, jar = nil, nil, nil, {}
        return store("clear", nil, cb)
    end

    return session
end

return M
