-- =============================================================================
-- core/base64.lua — Pure Lua RFC 4648 Base64 codec for cropped PNG icon saves
-- and offline preview staging inside ark.partner_studio.
-- =============================================================================

local M = {}

local ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
local DEC_MAP = {}
for i = 1, #ALPHABET do
    DEC_MAP[string.byte(ALPHABET, i)] = i - 1
end

--- Strip optional `data:image/png;base64,` prefix and whitespace, then decode.
---@param input string
---@return string?, string?
function M.decode(input)
    if type(input) ~= "string" or #input == 0 then
        return nil, "empty base64 payload"
    end
    local comma = input:find(",", 1, true)
    if comma and input:sub(1, 5) == "data:" then
        input = input:sub(comma + 1)
    end
    -- Hard cap: 8 MiB encoded (~6 MiB binary) protects Lua memory budget
    if #input > 8 * 1024 * 1024 then
        return nil, "base64 payload exceeds 8 MiB limit"
    end
    if ark and ark.storage and ark.storage.decode_base64 then
        return ark.storage.decode_base64(input)
    end

    local out = {}
    local out_n = 0
    local a, b, c, d
    local idx = 1
    local len = #input
    local vals = { 0, 0, 0, 0 }
    local count = 0
    local pad = 0

    while idx <= len do
        local byte = string.byte(input, idx)
        idx = idx + 1
        if byte == 61 then -- '='
            count = count + 1
            vals[count] = 0
            pad = pad + 1
        else
            local v = DEC_MAP[byte]
            if v ~= nil then
                if pad > 0 then
                    return nil, "unexpected character after base64 padding"
                end
                count = count + 1
                vals[count] = v
            elseif byte ~= 32 and byte ~= 9 and byte ~= 10 and byte ~= 13 then
                return nil, "invalid base64 character"
            end
        end

        if count == 4 then
            a, b, c, d = vals[1], vals[2], vals[3], vals[4]
            local n = (a << 18) | (b << 12) | (c << 6) | d
            out_n = out_n + 1
            if pad == 0 then
                out[out_n] = string.char((n >> 16) & 0xFF, (n >> 8) & 0xFF, n & 0xFF)
            elseif pad == 1 then
                out[out_n] = string.char((n >> 16) & 0xFF, (n >> 8) & 0xFF)
            elseif pad == 2 then
                out[out_n] = string.char((n >> 16) & 0xFF)
            else
                return nil, "invalid base64 padding length"
            end
            count = 0
            pad = 0
        end
    end

    if count ~= 0 then
        return nil, "truncated base64 payload"
    end
    return table.concat(out)
end

---@param bytes string
---@return string
function M.encode(bytes)
    if type(bytes) ~= "string" or #bytes == 0 then
        return ""
    end
    local out = {}
    local out_n = 0
    local len = #bytes
    local i = 1
    while i <= len do
        local b1 = string.byte(bytes, i) or 0
        local b2 = string.byte(bytes, i + 1)
        local b3 = string.byte(bytes, i + 2)
        local n = (b1 << 16) | ((b2 or 0) << 8) | (b3 or 0)
        local c1 = string.sub(ALPHABET, ((n >> 18) & 63) + 1, ((n >> 18) & 63) + 1)
        local c2 = string.sub(ALPHABET, ((n >> 12) & 63) + 1, ((n >> 12) & 63) + 1)
        local c3 = b2 and string.sub(ALPHABET, ((n >> 6) & 63) + 1, ((n >> 6) & 63) + 1) or "="
        local c4 = b3 and string.sub(ALPHABET, (n & 63) + 1, (n & 63) + 1) or "="
        out_n = out_n + 1
        out[out_n] = c1 .. c2 .. c3 .. c4
        i = i + 3
    end
    return table.concat(out)
end

return M
