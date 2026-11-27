-- Opt-in Community / Local Test Server Router Mod (migrated from PatchedGame .so hunks #13/#14).
-- Replaces hardcoded .data ciphertext patching with a runtime HttpClient::send URL prefix router.
-- Disabled by default until the user explicitly configures `auth_url` / `api_url` in mod storage
-- (or adds `backend_route <from> <to>` lines to `net_endpoints.cfg`).

if not ark.net or not ark.net.register_backend_route then
    ark.log("warn", "社区后端路由需要 ark.net.register_backend_route")
    return
end

local DEFAULT_AUTH_ORIGIN = "https://auth.lowiro.com"
local DEFAULT_API_ORIGIN  = "https://arcapi-v3.lowiro.com/steeptennis/40"
local enabled_key = "ark.backend_router.enabled"

local function read_storage(key)
    if ark.storage and ark.storage.get then
        local v = ark.storage.get(key)
        if type(v) == "string" and v ~= "" then return v end
    end
    return nil
end

local function is_enabled()
    if ark.settings and ark.settings.get_option then
        local v = ark.settings.get_option(enabled_key)
        if v ~= nil then return v ~= 0 end
    end
    return false
end

local function apply_routes()
    ark.net.clear_backend_routes()
    if not is_enabled() then return end

    local auth_target = read_storage("auth_url")
    local api_target  = read_storage("api_url")
    local count = 0
    if auth_target then
        local ok, err = ark.net.register_backend_route(DEFAULT_AUTH_ORIGIN, auth_target)
        if ok then count = count + 1
        else ark.log("warn", "auth 路由配置无效: " .. tostring(err)) end
    end
    if api_target then
        local ok, err = ark.net.register_backend_route(DEFAULT_API_ORIGIN, api_target)
        if ok then count = count + 1
        else ark.log("warn", "api 路由配置无效: " .. tostring(err)) end
    end
    ark.log("info", "社区后端路由已应用 (" .. tostring(count) .. " 条, native=" ..
        tostring(ark.net.has_native_router and ark.net.has_native_router() or false) .. ")")
end

if ark.settings then
    ark.settings.add_category("features", "功能", 20)
    ark.settings.add_toggle(enabled_key, "features", "启用社区/测试服务器路由",
        "将认证与 API 前缀重定向至 mod 存储中配置的社区后端（默认关闭）", {"关闭", "打开"}, 0)
    ark.settings.on_change(enabled_key, function() apply_routes() end)
end

if ark.mod_settings then
    local syncing = false
    ark.mod_settings.add_category("network", "社区后端路由", 10)
    local cur = (ark.settings and ark.settings.get_option(enabled_key)) or 0
    ark.mod_settings.add_toggle("enabled", "network", "启用后端重定向",
        "需通过 storage(auth_url/api_url) 或 net_endpoints.cfg 配置目标地址", {"关闭", "打开"}, cur)
    ark.mod_settings.on_change("enabled", function(_, opt)
        if syncing then return end
        syncing = true
        if ark.settings then ark.settings.set_option(enabled_key, opt) end
        syncing = false
        apply_routes()
    end)
end

apply_routes()
