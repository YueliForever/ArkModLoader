-- Persist only values across the Studio pop. The host owns the actual request.
local M = {}
local active

function M.capture(song_id, diff)
    if active then return nil, "已有开局请求" end
    local target = { song_id = song_id, diff = diff }
    if ark.play and ark.play.request_launch and ark.catalog and ark.catalog.resolve_song then
        local ref = ark.catalog.resolve_song(song_id, diff)
        if not ref or not ref.found or not ref.playable then return nil, "谱面尚未就绪" end
        target.provider = ref.provider_mod_id
        target.asset_revision = ref.asset_revision
        target.expected_catalog_revision = ref.catalog_revision
    end
    return target
end

function M.submit(target, opts)
    if active then return nil, "已有开局请求" end
    if type(opts) == "table" then
        for k, v in pairs(opts) do
            target[k] = v
        end
    end
    if not ark.play or not ark.play.request_launch then
        if not (ark.play and ark.play.launch) then return nil, "缺少开局接口" end
        return ark.play.launch(target.song_id, target.diff, target)
    end
    target.expected_scene_generation = ark.scenes.generation()
    local id, err = ark.play.request_launch(target.song_id, target.diff, target)
    if not id then return nil, err end
    active = id
    return true, nil, id
end

function M.cancel()
    if active then return ark.play.cancel_launch(active) end
end

function M.poll()
    if not active then return end
    local result = ark.play.get_launch_status(active)
    if result and (result.phase == "preparing" or result.phase == "committed"
        or result.phase == "awaiting_confirmation") then return end
    active = nil
    return result or { phase = "unconfirmed", diagnostic = "receipt_expired" }
end

return M
